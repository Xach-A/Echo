// Downloads one file over HTTPS (WinHTTP) and checks it before keeping it:
// exact size and SHA-256. Used only when the user asks for it (the networks of
// the AI voices, VB-CABLE, an update).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace echo::win {

struct DownloadProgress {
    std::atomic<uint64_t> done{0}, total{0};
    std::atomic<bool> cancel{false};
};

// Saves `url` to `dest` (through dest + ".part", moved into place only when
// the size and SHA-256 match). When the connection breaks it goes on where it
// was, a few times; what is there by then stays for the next call. Cancelled,
// nothing stays. Blocks; run it on a worker thread.
bool downloadFile(const std::string& url, const std::wstring& dest, uint64_t expectedSize, const std::string& sha256Hex,
                  DownloadProgress& progress, std::string* error);

// The same from anywhere (tests). `read` hands over the file from its byte
// `from` on, or from an earlier one, until take(where they belong, bytes,
// count) is false. It returns false if it broke off; `again` says whether
// another attempt may help. `pause` is the wait before the first of those, in
// seconds.
using DownloadTake = std::function<bool(uint64_t at, const char* bytes, size_t count)>;
using DownloadRead = std::function<bool(uint64_t from, const DownloadTake& take, bool* again, std::string* error)>;
bool downloadFrom(const DownloadRead& read, const std::wstring& dest, uint64_t expectedSize, const std::string& sha256Hex,
                  DownloadProgress& progress, std::string* error, double pause = 1.0);

// Fetches a small text resource over HTTPS (at most `maxBytes`), with extra
// request `headers` ("Name: value" lines, each ending in CR LF, or nullptr). `httpStatus` gets the
// server's status code; anything but 200 fails. Blocks.
bool httpGetText(const std::string& url, const wchar_t* headers, std::string& out, size_t maxBytes, int* httpStatus,
                 std::string* error);

// SHA-256 of a file, lowercase hex ("" if it can't be read).
std::string sha256File(const std::wstring& path);

} // namespace echo::win
