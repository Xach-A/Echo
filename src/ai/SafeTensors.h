// Reads .safetensors files (Hugging Face's format for model weights): a JSON
// table of contents, then the raw numbers. Nothing in one is ever run.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace echo::ai {

class SafeTensors {
public:
    struct Entry {
        std::string dtype; // "F32", "F16", "BF16", "I64", "I32", "U8"...
        std::vector<int64_t> shape;
        uint64_t begin = 0, end = 0; // bytes, from the end of the table of contents
        int64_t count() const;
    };

    SafeTensors() = default;
    SafeTensors(const SafeTensors&) = delete;
    SafeTensors& operator=(const SafeTensors&) = delete;
    ~SafeTensors() { close(); }

    // Reads the table of contents and checks it against the file's size.
    bool open(const std::wstring& path, std::string* error);
    void close();

    const Entry* find(const std::string& name) const;
    const std::map<std::string, Entry>& entries() const { return entries_; }
    // The file's own remarks ("__metadata__"): "" if it has none by that name.
    std::string note(const std::string& name) const;

    // A tensor's values as float, row by row (half precision and whole numbers
    // are converted). Several threads may read at once.
    bool read(const std::string& name, std::vector<float>& out, std::string* error) const;

private:
    FILE* file_ = nullptr;
    mutable std::mutex reading_;
    uint64_t data_ = 0; // where the numbers start
    std::map<std::string, Entry> entries_;
    std::map<std::string, std::string> notes_;
};

} // namespace echo::ai
