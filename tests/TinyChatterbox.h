// A tiny voice model with made-up weights in the form of the realistic Girl
// Voice's, and voices for it. Nothing of them is stored: the numbers are worked
// out from the tensors' names, here and in tools/make_chatterbox_test_data.py,
// which wrote the list of tensors and what the published program makes of them
// (tests/data/chatterbox).
#pragma once

#include <process.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "ai/ChatterboxVoice.h"
#include "ai/SafeTensors.h"
#include "core/Text.h"

namespace echo::test {

inline std::wstring chatterboxData(const std::string& name) { return utf8ToWide(std::string(ECHO_TEST_DATA_DIR) + "/chatterbox/" + name); }

// Even random numbers from -1 to 1 that belong to this name.
inline std::vector<float> madeOf(const std::string& name, size_t count) {
    uint64_t h = 0xCBF29CE484222325u;
    for (const char c : name) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001B3u;
    std::vector<float> v(count);
    for (size_t i = 0; i < count; ++i) {
        uint64_t z = h + (i + 1) * 0x9E3779B97F4A7C15u;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
        z ^= z >> 31;
        v[i] = static_cast<float>(static_cast<double>(z >> 40) / 8388608.0 - 1.0);
    }
    return v;
}

struct Tensor {
    std::string name, dtype;
    std::vector<int64_t> shape;
    std::vector<uint8_t> bytes;
    static Tensor floats(const std::string& name, std::vector<int64_t> shape, const std::vector<float>& v) {
        Tensor t{name, "F32", std::move(shape), std::vector<uint8_t>(v.size() * 4)};
        std::memcpy(t.bytes.data(), v.data(), t.bytes.size());
        return t;
    }
};

// As the format's own library writes it.
inline std::string safeTensors(const std::vector<Tensor>& tensors, const std::map<std::string, std::string>& notes = {}) {
    std::ostringstream head;
    std::string data;
    head << "{";
    if (!notes.empty()) {
        head << "\"__metadata__\":{";
        const char* comma = "";
        for (const auto& [k, v] : notes) head << comma << '"' << k << "\":\"" << v << '"', comma = ",";
        head << "},";
    }
    const char* comma = "";
    for (const Tensor& t : tensors) {
        head << comma << '"' << t.name << "\":{\"dtype\":\"" << t.dtype << "\",\"shape\":[";
        for (size_t k = 0; k < t.shape.size(); ++k) head << (k ? "," : "") << t.shape[k];
        head << "],\"data_offsets\":[" << data.size() << "," << data.size() + t.bytes.size() << "]}";
        data.append(reinterpret_cast<const char*>(t.bytes.data()), t.bytes.size());
        comma = ",";
    }
    head << "}";
    std::string text = head.str(), file(8, '\0');
    text.append((8 - text.size() % 8) % 8, ' ');
    for (int k = 0; k < 8; ++k) file[static_cast<size_t>(k)] = static_cast<char>(static_cast<uint64_t>(text.size()) >> (8 * k) & 0xFF);
    return file + text + data;
}

// A file for this run of the tests alone (several may run at once); all of
// them are gone afterwards.
inline std::wstring tempFile(const std::wstring& name) {
    static const struct Folder {
        std::filesystem::path path = std::filesystem::temp_directory_path() / (L"echo-tests-chatterbox-" + std::to_wstring(_getpid()));
        Folder() { std::filesystem::create_directories(path); }
        ~Folder() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } folder;
    return (folder.path / name).wstring();
}

inline void writeFile(const std::wstring& path, const std::string& bytes) {
    std::ofstream f(std::filesystem::path(path), std::ios::binary);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// The model as a file. `distilled`: in the form that takes fewer steps.
// `without`: this tensor is missing.
inline std::wstring tinyChatterbox(bool distilled = false, const std::string& without = {}) {
    std::ifstream list{std::filesystem::path(chatterboxData("model.txt"))};
    std::vector<Tensor> tensors;
    std::string line;
    while (std::getline(list, line)) {
        std::istringstream s(line);
        std::string name, shape, centre, size;
        std::getline(s, name, '|');
        std::getline(s, shape, '|');
        std::getline(s, centre, '|');
        std::getline(s, size, '|');
        if (name == without || (!distilled && name.find("time_embed_mixer") != std::string::npos)) continue;
        std::vector<int64_t> dims;
        size_t count = 1;
        std::istringstream d(shape);
        for (int64_t n; d >> n; count *= static_cast<size_t>(n)) dims.push_back(n);
        std::vector<float> v = madeOf(name, count);
        const float c = std::stof(centre), k = std::stof(size);
        for (float& x : v) x = x * k + c;
        tensors.push_back(Tensor::floats(name, dims, v));
    }
    const std::wstring path = tempFile(distilled ? L"tiny-distilled.safetensors" : without.empty() ? L"tiny.safetensors" : L"tiny-damaged.safetensors");
    writeFile(path, safeTensors(tensors));
    return path;
}

// Voices for it: 140 tokens (5.6 s) each.
inline std::wstring tinyVoices(const std::vector<std::string>& ids = {"mia", "chloe", "ella", "ruby", "nora", "lena"}) {
    std::vector<Tensor> tensors;
    std::map<std::string, std::string> notes;
    constexpr int kTokens = 140;
    for (const std::string& id : ids) {
        std::vector<float> tokens = madeOf(id + ".tokens", kTokens), mel = madeOf(id + ".mel", 80 * 2 * kTokens);
        for (float& t : tokens) t = std::floor((t + 1.0f) * 13.5f);
        for (float& m : mel) m = m * 2.0f - 4.0f;
        tensors.push_back(Tensor::floats(id + ".tokens", {kTokens}, tokens));
        tensors.push_back(Tensor::floats(id + ".mel", {80, 2 * kTokens}, mel));
        tensors.push_back(Tensor::floats(id + ".print", {16}, madeOf(id + ".print", 16)));
        notes[id] = "The voice " + id;
    }
    const std::wstring path = tempFile(ids.size() > 1 ? L"voices.safetensors" : L"one-voice.safetensors");
    writeFile(path, safeTensors(tensors, notes));
    return path;
}

} // namespace echo::test
