#include "ai/SafeTensors.h"

#include <cstring>

#include "ai/OnnxGraph.h" // halfToFloat
#include "nlohmann/json.hpp"

namespace echo::ai {

namespace {

constexpr uint64_t kMostHeader = 100u << 20; // the format's own limit

int widthOf(const std::string& dtype) {
    if (dtype == "F64" || dtype == "I64" || dtype == "U64") return 8;
    if (dtype == "F32" || dtype == "I32" || dtype == "U32") return 4;
    if (dtype == "F16" || dtype == "BF16" || dtype == "I16" || dtype == "U16") return 2;
    if (dtype == "I8" || dtype == "U8" || dtype == "BOOL") return 1;
    return 0;
}

template <class T> void convert(const std::vector<uint8_t>& raw, std::vector<float>& out) {
    for (size_t k = 0; k < out.size(); ++k) {
        T v;
        std::memcpy(&v, raw.data() + k * sizeof(T), sizeof(T));
        out[k] = static_cast<float>(v);
    }
}

} // namespace

int64_t SafeTensors::Entry::count() const {
    int64_t n = 1;
    for (int64_t d : shape) n *= d;
    return n;
}

void SafeTensors::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
    entries_.clear();
    notes_.clear();
}

bool SafeTensors::open(const std::wstring& path, std::string* error) {
    auto fail = [&](const char* why) {
        close();
        if (error) *error = why;
        return false;
    };
    close();
    file_ = _wfopen(path.c_str(), L"rb");
    if (!file_) return fail("The file can't be opened");
    _fseeki64(file_, 0, SEEK_END);
    const int64_t size = _ftelli64(file_);
    _fseeki64(file_, 0, SEEK_SET);
    uint8_t length[8];
    if (size < 8 || std::fread(length, 1, 8, file_) != 8) return fail("Not a .safetensors file");
    uint64_t header = 0;
    for (int k = 7; k >= 0; --k) header = header << 8 | length[k];
    if (header < 2 || header > kMostHeader || header > static_cast<uint64_t>(size) - 8) return fail("Not a .safetensors file");
    std::string text(static_cast<size_t>(header), '\0');
    if (std::fread(text.data(), 1, text.size(), file_) != text.size()) return fail("The file is incomplete");
    data_ = 8 + header;
    const uint64_t bytes = static_cast<uint64_t>(size) - data_;
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) return fail("The file's table of contents is damaged");
    for (const auto& [name, v] : j.items()) {
        if (!v.is_object()) return fail("The file's table of contents is damaged");
        if (name == "__metadata__") {
            for (const auto& [key, text2] : v.items())
                if (text2.is_string()) notes_[key] = text2.get<std::string>();
            continue;
        }
        const auto type = v.find("dtype"), shape = v.find("shape"), offsets = v.find("data_offsets");
        if (type == v.end() || !type->is_string() || shape == v.end() || !shape->is_array() || offsets == v.end() ||
            !offsets->is_array() || offsets->size() != 2 || !(*offsets)[0].is_number_unsigned() || !(*offsets)[1].is_number_unsigned())
            return fail("The file's table of contents is damaged");
        Entry e;
        e.dtype = type->get<std::string>();
        // Counted in a way that can't overflow, whatever the file says.
        uint64_t count = 1;
        for (const auto& d : *shape) {
            const int64_t dim = d.is_number_integer() ? d.get<int64_t>() : -1;
            if (dim < 0) return fail("The file's table of contents is damaged");
            e.shape.push_back(dim);
            count = dim == 0 ? 0 : count > bytes / static_cast<uint64_t>(dim) ? bytes + 1 : count * static_cast<uint64_t>(dim);
        }
        e.begin = (*offsets)[0].get<uint64_t>();
        e.end = (*offsets)[1].get<uint64_t>();
        const uint64_t width = static_cast<uint64_t>(widthOf(e.dtype));
        if (e.begin > e.end || e.end > bytes || (width && (count > bytes || e.end - e.begin != count * width)))
            return fail("The file is incomplete or damaged");
        entries_.emplace(name, std::move(e));
    }
    return true;
}

const SafeTensors::Entry* SafeTensors::find(const std::string& name) const {
    const auto it = entries_.find(name);
    return it == entries_.end() ? nullptr : &it->second;
}

std::string SafeTensors::note(const std::string& name) const {
    const auto it = notes_.find(name);
    return it == notes_.end() ? std::string() : it->second;
}

bool SafeTensors::read(const std::string& name, std::vector<float>& out, std::string* error) const {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const Entry* e = find(name);
    if (!e) return fail("'" + name + "' is missing");
    if (!widthOf(e->dtype)) return fail("'" + name + "' has an unknown number type");
    out.resize(static_cast<size_t>(e->count()));
    const size_t bytes = static_cast<size_t>(e->end - e->begin);
    const bool asIs = e->dtype == "F32";
    std::vector<uint8_t> raw(asIs ? 0 : bytes);
    {
        std::lock_guard<std::mutex> lock(reading_);
        if (_fseeki64(file_, static_cast<int64_t>(data_ + e->begin), SEEK_SET) != 0 ||
            std::fread(asIs ? static_cast<void*>(out.data()) : raw.data(), 1, bytes, file_) != bytes)
            return fail("The file can't be read");
    }
    if (asIs) return true;
    if (e->dtype == "F16" || e->dtype == "BF16") {
        const bool brain = e->dtype == "BF16";
        for (size_t k = 0; k < out.size(); ++k) {
            uint16_t h;
            std::memcpy(&h, raw.data() + 2 * k, 2);
            if (brain) { // the upper half of a float
                const uint32_t bits = static_cast<uint32_t>(h) << 16;
                std::memcpy(&out[k], &bits, 4);
            } else {
                out[k] = halfToFloat(h);
            }
        }
    } else if (e->dtype == "F64") convert<double>(raw, out);
    else if (e->dtype == "I64") convert<int64_t>(raw, out);
    else if (e->dtype == "U64") convert<uint64_t>(raw, out);
    else if (e->dtype == "I32") convert<int32_t>(raw, out);
    else if (e->dtype == "U32") convert<uint32_t>(raw, out);
    else if (e->dtype == "I16") convert<int16_t>(raw, out);
    else if (e->dtype == "U16") convert<uint16_t>(raw, out);
    else if (e->dtype == "I8") convert<int8_t>(raw, out);
    else convert<uint8_t>(raw, out); // U8, BOOL
    return true;
}

} // namespace echo::ai
