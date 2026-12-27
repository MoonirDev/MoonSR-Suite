// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gpu/lossless.h"
#include <bcrypt.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

namespace lossless {
using namespace moonsr::ls;
namespace fs = std::filesystem;

inline fs::path Locate() {
    wchar_t path[1024]{};
    DWORD count = GetEnvironmentVariableW(L"MOONSR_LOSSLESS_DLL", path, DWORD(std::size(path)));
    if (count) return count < std::size(path) ? fs::path(path) : fs::path{};
    auto value = [&](HKEY root, LPCWSTR key, LPCWSTR name) -> fs::path {
        DWORD bytes = sizeof(path);
        return RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, path, &bytes) == ERROR_SUCCESS
            ? fs::path(path) : fs::path{};
    };
    const auto install = value(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 993090", L"InstallLocation");
    if (!install.empty() && fs::is_regular_file(install / L"Lossless.dll")) return install / L"Lossless.dll";
    auto steam = value(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (steam.empty()) steam = L"C:\\Program Files (x86)\\Steam";
    const auto suffix = L"steamapps\\common\\Lossless Scaling\\Lossless.dll";
    if (fs::is_regular_file(steam / suffix)) return steam / suffix;
    std::ifstream vdf(steam / L"steamapps\\libraryfolders.vdf");
    for (std::string line; std::getline(vdf, line);) {
        auto key = line.find("\"path\"");
        if (key == line.npos) continue;
        auto start = line.find('"', key + 6), end = line.rfind('"');
        if (start >= end) continue;
        auto library = fs::path(std::u8string(reinterpret_cast<const char8_t*>(line.data() + start + 1), end - start - 1));
        if (library.is_absolute() && fs::is_regular_file(library / suffix)) return library / suffix;
    }
    return {};
}

struct Resources {
    unsigned available = 0;
    std::array<std::vector<BYTE>, 433> blobs;

    // Hash length-prefixed resource groups independently. Executable code, paths and unrelated
    // PE metadata do not participate. Never run DllMain or write extracted programs to disk.
    bool Verify(HMODULE file, int first, int last, std::string_view digest) {
        std::vector<BYTE> data;
        for (int i = first; i <= last; ++i) {
            HRSRC r = FindResourceW(file, MAKEINTRESOURCEW(i), RT_RCDATA);
            if (!r) return false;
            DWORD n = SizeofResource(file, r);
            auto p = static_cast<const BYTE*>(LockResource(LoadResource(file, r)));
            if (!p || n < 32 || n > 256 * 1024 || memcmp(p, "DXBC", 4)) return false;
            for (int shift : {0, 8, 16, 24}) data.push_back(BYTE(n >> shift));
            data.insert(data.end(), p, p + n);
        }
        BYTE hash[32]{};
        if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data.data(), ULONG(data.size()), hash, sizeof(hash)) < 0)
            return false;
        constexpr char hex[] = "0123456789abcdef";
        size_t pos = 0;
        for (BYTE b : hash)
            if (hex[b >> 4] != digest[pos++] || hex[b & 15] != digest[pos++]) return false;
        // Keep only the exact bytes checked above. Steam can replace its file while MoonSR is running.
        pos = 0;
        for (int i = first; i <= last; ++i) {
            DWORD length;
            memcpy(&length, data.data()+pos, sizeof(length));
            pos += sizeof(length);
            blobs[i].assign(data.data()+pos, data.data()+pos+length);
            pos += length;
        }
        return true;
    }

    Resources() {
        const auto path = Locate();
        if (!path.is_absolute() || path.native().starts_with(L"\\\\")) return;
        std::unique_ptr<HINSTANCE__, decltype(&FreeLibrary)> file(
            LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE), FreeLibrary);
        if (!file) return;
        if (Verify(file.get(), 401, 432, "3514a3db9af6e18275760fe150423f190913782445cc13e6cbba9498de359805"))
            available |= 1u << FG4;
        if (Verify(file.get(), 255, 302, "52fb595f8e56dfb4849b588e93e9d4d83b5210f39f7367c794bac7d7ac466e37"))
            available |= (1u << FG3) | (1u << FG3Fast);
        if (Verify(file.get(), 162, 242, "3a6636f9a774dd4e1421292146c8a4bcfc0e2457ec2a091a87348978f02a390a"))
            available |= (1u << FG2) | (1u << FG2Fast) | (1u << FG1);
        if (Verify(file.get(), 101, 161, "960dbe1048f28284d1b3ec558f4b0eb957d8ed55f3df2e08c6669dde8a456840") &&
            Verify(file.get(), 243, 253, "9b4e6904704ae6e848be1ef3c0792bff2a8828aa84061b603ba33a2fba8ed307"))
            for (unsigned i = LS1; i <= Nearest; ++i) available |= 1u << i;
    }
};

inline const Resources& Installed() {
    static const Resources data;
    return data;
}
} // namespace lossless
