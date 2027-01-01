// Updates: comparing versions, picking the newest release from GitHub's
// list, and reading SHA256SUMS.txt. (Asking GitHub for real:
// `echo_hwtest update-check`.) And downloads that break off.
#include "doctest/doctest.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

#include "audio/Download.h"
#include "session/Updates.h"

using namespace echo;

TEST_CASE("updates: versions are read and compared") {
    const auto v = updates::parseVersion("v0.1.2");
    CHECK(v.valid);
    CHECK(v.major == 0);
    CHECK(v.minor == 1);
    CHECK(v.patch == 2);
    CHECK(updates::parseVersion("1.10.0-beta").valid);
    CHECK_FALSE(updates::parseVersion("latest").valid);
    CHECK_FALSE(updates::parseVersion("v1.2").valid);
    CHECK(updates::compare(updates::parseVersion("0.1.10"), updates::parseVersion("0.1.9")) > 0);
    CHECK(updates::compare(updates::parseVersion("1.0.0"), updates::parseVersion("0.9.9")) > 0);
    CHECK(updates::compare(updates::parseVersion("v0.2.0"), updates::parseVersion("0.2.0")) == 0);
    CHECK(updates::compare(updates::parseVersion("0.1.0"), updates::parseVersion("0.1.1")) < 0);
}

TEST_CASE("updates: the newest published release newer than this Echo is picked, with its installer") {
    // As GitHub lists releases (newest first, but not necessarily by version).
    const std::string json = R"([
      {"tag_name": "v0.3.0", "draft": true, "prerelease": false, "assets": []},
      {"tag_name": "v0.2.0", "name": "Echo 0.2.0", "draft": false, "prerelease": true, "body": "**New**\n- things",
       "html_url": "https://github.com/x/y/releases/tag/v0.2.0",
       "assets": [
         {"name": "Echo-0.2.0-portable-win64.zip", "size": 10, "browser_download_url": "https://example.com/zip"},
         {"name": "Echo-0.2.0-setup-win64.exe", "size": 9000000, "browser_download_url": "https://example.com/setup"},
         {"name": "SHA256SUMS.txt", "size": 191, "browser_download_url": "https://example.com/sums"}]},
      {"tag_name": "v0.1.5", "draft": false, "prerelease": false, "assets": []},
      {"tag_name": "nightly", "draft": false, "prerelease": true, "assets": []}
    ])";
    updates::Release r;
    std::string err;
    REQUIRE(updates::newerRelease(json, "0.1.0", r, &err));
    CHECK(r.version == "0.2.0"); // the draft 0.3.0 is skipped, the pre-release counts
    CHECK(r.prerelease);
    CHECK(r.installerName == "Echo-0.2.0-setup-win64.exe");
    CHECK(r.installerUrl == "https://example.com/setup");
    CHECK(r.installerBytes == 9000000u);
    CHECK(r.sumsUrl == "https://example.com/sums");
    CHECK(r.pageUrl == "https://github.com/x/y/releases/tag/v0.2.0");
    CHECK(r.notes.find("things") != std::string::npos);
    // Up to date: nothing newer, and no error.
    CHECK_FALSE(updates::newerRelease(json, "0.2.0", r, &err));
    CHECK(err.empty());
    CHECK_FALSE(updates::newerRelease("[]", "0.1.0", r, &err));
    CHECK(err.empty());
    // An error from GitHub, or not JSON at all.
    CHECK_FALSE(updates::newerRelease(R"({"message": "API rate limit exceeded"})", "0.1.0", r, &err));
    CHECK(err.find("rate limit") != std::string::npos);
    CHECK_FALSE(updates::newerRelease("<html>", "0.1.0", r, &err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("updates: the installer's checksum is read from SHA256SUMS.txt") {
    const std::string sums =
        "EA8D4A977D91DCACA3D971CD16A3D6BFA398B856C0DA264DE6382CD6F94BBC7D  Echo-0.1.0-portable-win64.zip\r\n"
        "c3538a27d5ec62b6e836dca292e9b9ea207bd7351307ceb520093fb51f0013f8 *Echo-0.1.0-setup-win64.exe\r\n";
    CHECK(updates::checksumFor(sums, "Echo-0.1.0-setup-win64.exe") ==
          "c3538a27d5ec62b6e836dca292e9b9ea207bd7351307ceb520093fb51f0013f8");
    CHECK(updates::checksumFor(sums, "Echo-0.1.0-portable-win64.zip") ==
          "ea8d4a977d91dcaca3d971cd16a3d6bfa398b856c0da264de6382cd6f94bbc7d");
    CHECK(updates::checksumFor(sums, "Echo-0.1.0-setup-win64").empty());
    CHECK(updates::checksumFor("not a list", "x").empty());
}

TEST_CASE("download: goes on where it broke off, and only the right file stays") {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / ("echo-test-download-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(dir, ec);
    const fs::path dest = dir / "sub" / "file.bin", part = dest.wstring() + L".part";
    std::vector<char> file(1000000);
    std::mt19937 rng(3);
    for (char& c : file) c = static_cast<char>(rng());
    const auto save = [&](const fs::path& p, const std::vector<char>& bytes) {
        fs::create_directories(p.parent_path(), ec);
        FILE* f = _wfopen(p.c_str(), L"wb");
        REQUIRE(f);
        std::fwrite(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
    };
    save(dir / "same.bin", file);
    const std::string sha = win::sha256File((dir / "same.bin").wstring());

    // A server that breaks off after `most` bytes a call (or `lasts` calls in
    // all), and may not know how to start in the middle.
    std::vector<uint64_t> asked;
    win::DownloadProgress progress;
    const auto server = [&](uint64_t most, size_t lasts = 1000, bool middle = true) {
        asked.clear();
        return [&, most, lasts, middle](uint64_t from, const win::DownloadTake& take, bool*, std::string* why) {
            asked.push_back(from);
            uint64_t at = middle ? from : 0;
            const uint64_t end = asked.size() > lasts ? at : std::min<uint64_t>(file.size(), at + most);
            while (at < end) {
                const size_t n = static_cast<size_t>(std::min<uint64_t>(65536, end - at));
                if (!take(at, &file[static_cast<size_t>(at)], n)) return false;
                at += n;
            }
            *why = "It broke";
            return at == file.size();
        };
    };
    std::string err;
    const auto get = [&](const win::DownloadRead& from, const std::string& sum) {
        err.clear();
        return win::downloadFrom(from, dest.wstring(), file.size(), sum, progress, &err, 0.001);
    };
    const auto arrived = [&] {
        const bool there = win::sha256File(dest.wstring()) == sha && !fs::exists(part);
        fs::remove(dest, ec);
        return there;
    };
    using Asked = std::vector<uint64_t>;

    REQUIRE_MESSAGE(get(server(300000), sha), err);
    CHECK(asked == Asked{0, 300000, 600000, 900000});
    CHECK(progress.done == file.size());
    CHECK(arrived());
    // Nobody answers: it gives up, nothing stays.
    CHECK_FALSE(get(server(0), sha));
    CHECK(err == "It broke");
    CHECK(asked.size() == 5);
    CHECK_FALSE(fs::exists(part));
    // The connection is gone for good: the next call goes on.
    CHECK_FALSE(get(server(200000, 2), sha));
    CHECK(asked == Asked{0, 200000, 400000, 400000, 400000, 400000, 400000});
    CHECK(fs::file_size(part) == 400000);
    REQUIRE_MESSAGE(get(server(file.size()), sha), err);
    CHECK(asked == Asked{400000});
    CHECK(arrived());
    // What was there is of another file: all of it again.
    save(part, std::vector<char>(500000, 'x'));
    REQUIRE_MESSAGE(get(server(file.size()), sha), err);
    CHECK(asked == Asked{500000, 0});
    CHECK(arrived());
    save(part, std::vector<char>(file.size() + 1, 'x')); // (more than there is to be)
    REQUIRE_MESSAGE(get(server(file.size()), sha), err);
    CHECK(asked == Asked{0});
    CHECK(arrived());
    // A server that always starts at the beginning.
    save(part, std::vector<char>(file.begin(), file.begin() + 700000));
    REQUIRE_MESSAGE(get(server(file.size(), 1000, false), sha), err);
    CHECK(asked == Asked{700000});
    CHECK(arrived());
    // The wrong file, or a longer one.
    CHECK_FALSE(get(server(file.size()), std::string(64, '0')));
    CHECK(err.find("checksum") != std::string::npos);
    CHECK_FALSE((fs::exists(part) || fs::exists(dest)));
    CHECK_FALSE(win::downloadFrom(server(file.size()), dest.wstring(), 500000, sha, progress, &err, 0.001));
    CHECK(err.find("larger") != std::string::npos);
    CHECK_FALSE((fs::exists(part) || fs::exists(dest)));
    // A server that says no is asked once.
    int calls = 0;
    CHECK_FALSE(get([&](uint64_t, const win::DownloadTake&, bool* again, std::string* why) {
        ++calls;
        *again = false;
        *why = "The server answered 404";
        return false;
    }, sha));
    CHECK(calls == 1);
    CHECK(err == "The server answered 404");
    // Cancelled while bytes come, and while it waits for the next attempt.
    CHECK_FALSE(get([&](uint64_t from, const win::DownloadTake& take, bool*, std::string*) {
        const bool first = take(from, file.data(), 1000);
        progress.cancel = true;
        return first && take(from + 1000, file.data(), 1000);
    }, sha));
    CHECK(err == "Cancelled");
    CHECK_FALSE((fs::exists(part) || fs::exists(dest)));
    progress.cancel = false;
    std::thread soon([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        progress.cancel = true;
    });
    const auto t = std::chrono::steady_clock::now();
    CHECK_FALSE(win::downloadFrom(server(200000, 1), dest.wstring(), file.size(), sha, progress, &err, 60.0));
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() < 5.0);
    soon.join();
    CHECK(err == "Cancelled");
    CHECK_FALSE((fs::exists(part) || fs::exists(dest)));
    fs::remove_all(dir, ec);
}
