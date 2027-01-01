#include "audio/Download.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

#include "Version.h"
#include "core/Text.h"

namespace echo::win {

namespace {

class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0)
            ok_ = BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) == 0;
    }
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    void add(const void* p, size_t n) {
        if (ok_) ok_ = BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(p)), static_cast<ULONG>(n), 0) == 0;
    }
    std::string hex() {
        unsigned char d[32];
        if (!ok_ || BCryptFinishHash(hash_, d, sizeof(d), 0) != 0) return {};
        ok_ = false;
        char buf[65];
        for (int i = 0; i < 32; ++i) std::snprintf(buf + 2 * i, 3, "%02x", d[i]);
        return buf;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    bool ok_ = false;
};

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
};

} // namespace

std::string sha256File(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return {};
    Sha256 sha;
    std::vector<char> buf(1 << 20);
    size_t n;
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) sha.add(buf.data(), n);
    std::fclose(f);
    return sha.hex();
}

namespace {

// Sends an HTTPS GET (redirects followed) and waits for the answer's headers.
// `patience`: milliseconds without a byte before it counts as interrupted.
bool openGet(const std::string& url, const wchar_t* headers, Handle& session, Handle& connect, Handle& request, DWORD& status,
             std::string* error, int patience = 30000) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const std::wstring wurl = utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return fail("Bad download address");
    session.h = WinHttpOpen(L"Echo/" ECHO_VERSION_WSTRING, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h) return fail("Can't start the download");
    WinHttpSetTimeouts(session.h, 0, 60000, 30000, patience);
    connect.h = WinHttpConnect(session.h, host, uc.nPort, 0);
    request.h = connect.h ? WinHttpOpenRequest(connect.h, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               WINHTTP_FLAG_SECURE)
                          : nullptr;
    if (!request.h ||
        !WinHttpSendRequest(request.h, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? static_cast<DWORD>(-1) : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
        return fail("Can't reach " + wideToUtf8(host) + " (check your internet connection)");
    status = 0;
    DWORD len = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                        WINHTTP_NO_HEADER_INDEX);
    return true;
}

} // namespace

bool httpGetText(const std::string& url, const wchar_t* headers, std::string& out, size_t maxBytes, int* httpStatus,
                 std::string* error) {
    Handle session, connect, request;
    DWORD status = 0;
    out.clear();
    if (!openGet(url, headers, session, connect, request, status, error)) return false;
    if (httpStatus) *httpStatus = static_cast<int>(status);
    std::vector<char> buf(1 << 16);
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request.h, buf.data(), static_cast<DWORD>(buf.size()), &got)) {
            if (error) *error = "The download was interrupted";
            return false;
        }
        if (got == 0) break;
        out.append(buf.data(), got);
        if (out.size() > maxBytes) {
            if (error) *error = "The answer is larger than expected";
            return false;
        }
    }
    if (status != 200) {
        if (error) *error = "The server answered " + std::to_string(status);
        return false;
    }
    return true;
}

bool downloadFrom(const DownloadRead& read, const std::wstring& dest, uint64_t expectedSize, const std::string& sha256Hex,
                  DownloadProgress& progress, std::string* error, double pause) {
    namespace fs = std::filesystem;
    constexpr int kTries = 5; // in a row without a byte
    std::error_code ec;
    const fs::path part = dest + L".part";
    fs::create_directories(part.parent_path(), ec);
    progress.total = expectedSize;
    const auto fail = [&](const std::string& why, bool keep = false) {
        if (!keep) fs::remove(part, ec);
        if (error) *error = why;
        return false;
    };
    for (bool afresh = false;; afresh = true) {
        // What an earlier attempt left is the start of it.
        const uintmax_t left = fs::file_size(part, ec);
        uint64_t have = ec || afresh || left > expectedSize ? 0 : left;
        const uint64_t before = have;
        progress.done = have;
        const fs::space_info disk = fs::space(part.parent_path(), ec);
        if (!ec && disk.available < expectedSize - have) return fail("Not enough disk space", true);
        FILE* f = _wfopen(part.c_str(), have ? L"r+b" : L"wb");
        if (!f) return fail("Can't write to " + wideToUtf8(part.wstring()), true);
        std::string why;
        bool keep = true;
        const auto take = [&](uint64_t at, const char* bytes, size_t count) {
            if (progress.cancel.load()) why = "Cancelled";
            else if (at > have) why = "The download was interrupted";
            else if (at + count > expectedSize) why = "The file is larger than expected";
            else if (_fseeki64(f, static_cast<long long>(at), SEEK_SET) != 0 || std::fwrite(bytes, 1, count, f) != count) why = "Not enough disk space";
            else {
                have = at + count;
                progress.done = have;
                return true;
            }
            keep = false;
            return false;
        };
        int idle = 0;
        while (have < expectedSize && keep) {
            const uint64_t had = have;
            bool again = true;
            std::string broke;
            if (read(have, take, &again, &broke)) broke = "The file is incomplete";
            if (have == expectedSize || !keep) break;
            idle = have == had ? idle + 1 : 0;
            for (double wait = again && idle < kTries ? pause * (1 << idle) : 0.0; wait > 0.0 && !progress.cancel.load(); wait -= 0.05)
                std::this_thread::sleep_for(std::chrono::duration<double>(std::min(wait, 0.05)));
            if (progress.cancel.load()) {
                why = "Cancelled";
                keep = false;
            } else if (!again || idle >= kTries) {
                why = broke;
                break;
            }
        }
        if (std::fclose(f) != 0 && why.empty()) {
            why = "Not enough disk space";
            keep = false;
        }
        if (!why.empty()) return fail(why, keep && have > 0);
        if (sha256File(part.wstring()) == sha256Hex) break;
        if (before == 0) return fail("The file doesn't match its checksum (not the expected file)");
        // (What was there may have been of another file: once more, all of it.)
    }
    fs::rename(part, dest, ec);
    return ec ? fail("Can't save " + wideToUtf8(dest)) : true;
}

bool downloadFile(const std::string& url, const std::wstring& dest, uint64_t expectedSize, const std::string& sha256Hex,
                  DownloadProgress& progress, std::string* error) {
    const auto read = [&](uint64_t from, const DownloadTake& take, bool* again, std::string* why) {
        Handle session, connect, request;
        DWORD status = 0;
        const std::wstring range = L"Range: bytes=" + std::to_wstring(from) + L"-\r\n";
        if (!openGet(url, from > 0 ? range.c_str() : nullptr, session, connect, request, status, why, 10000)) return false;
        if (status != 200 && status != 206) {
            *why = "The server answered " + std::to_string(status);
            *again = status == 408 || status == 429 || status >= 500;
            return false;
        }
        uint64_t at = status == 206 ? from : 0; // (a server may not know how to start in the middle)
        std::vector<char> buf(1 << 16);
        for (;;) {
            DWORD got = 0;
            if (!WinHttpReadData(request.h, buf.data(), static_cast<DWORD>(buf.size()), &got)) {
                *why = "The download was interrupted";
                return false;
            }
            if (got == 0) return true;
            if (!take(at, buf.data(), got)) return false;
            at += got;
        }
    };
    return downloadFrom(read, dest, expectedSize, sha256Hex, progress, error);
}

} // namespace echo::win
