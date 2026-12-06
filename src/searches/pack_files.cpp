#include "searches/pack_files.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace forevertas {
namespace {

std::vector<HandedPackFile> ReadHandedPackFiles() {
    std::vector<HandedPackFile> files;
#if defined(_WIN32)
    const std::wstring variable(kHandedPacksVariable, kHandedPacksVariable + sizeof kHandedPacksVariable - 1);
    std::vector<wchar_t> wide(32768);
    const DWORD length = GetEnvironmentVariableW(variable.c_str(), wide.data(), 32768);
    if (length == 0 || length >= 32768) return files;
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string listed(static_cast<std::size_t>(std::max(bytes, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(length), listed.data(), bytes, nullptr, nullptr);
    std::string_view rest(listed);
    while (!rest.empty()) {
        const std::size_t end = rest.find('\n');
        const std::string_view line = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        const std::size_t bar = line.rfind('|');
        if (bar == std::string_view::npos || bar == 0u) continue;
        HandedPackFile file;
        file.name = std::string(line.substr(0, bar));
        file.handle = static_cast<std::uintptr_t>(std::strtoull(std::string(line.substr(bar + 1)).c_str(), nullptr, 10));
        LARGE_INTEGER size{};
        if (file.handle == 0u || !GetFileSizeEx(reinterpret_cast<HANDLE>(file.handle), &size) || size.QuadPart <= 0)
            continue;
        file.size = static_cast<std::uint64_t>(size.QuadPart);
        files.push_back(std::move(file));
    }
#endif
    return files;
}

bool SameName(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

forevervalidator::ValidationError HandedPackError(forevervalidator::ValidationFailureReason reason,
                                                  const std::string &name, const char *diagnostic) {
    forevervalidator::ValidationError error;
    error.category = forevervalidator::ValidationErrorCategory::Asset;
    error.code = forevervalidator::ValidationErrorCode::AssetLoadingFailed;
    error.stage = forevervalidator::ValidationStage::AssetLoading;
    error.reason = reason;
    error.relatedAsset = name;
    error.diagnostic = diagnostic;
    return error;
}

}  // namespace

const std::vector<HandedPackFile> &HandedPackFiles() {
    static const std::vector<HandedPackFile> files = ReadHandedPackFiles();
    return files;
}

bool ReadHandedPackFile(const HandedPackFile &file, std::uint64_t offset, void *bytes, std::size_t count) {
#if defined(_WIN32)
    auto *out = static_cast<char *>(bytes);
    while (count > 0u) {
        // (at an offset: threads read the same handle at once)
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(offset);
        at.OffsetHigh = static_cast<DWORD>(offset >> 32);
        const DWORD wanted = static_cast<DWORD>(std::min<std::size_t>(count, std::size_t{1} << 24));
        DWORD read = 0;
        if (!ReadFile(reinterpret_cast<HANDLE>(file.handle), out, wanted, &read, &at) || read == 0) return false;
        out += read;
        offset += read;
        count -= read;
    }
    return true;
#else
    (void)file;
    (void)offset;
    (void)bytes;
    return count == 0u;
#endif
}

forevervalidator::Result<forevervalidator::AssetSource> OpenSearchPacks(const std::string &packDirectory) {
    using namespace forevervalidator;
    const std::vector<HandedPackFile> &handed = HandedPackFiles();
    if (handed.empty()) return OpenInstalledPackDirectory(packDirectory);
    return CreateAssetSource([&handed](const AssetRequest &request) -> Result<AssetBytes> {
        const std::string &name = request.logicalIdentifier;
        const auto found = std::find_if(handed.begin(), handed.end(),
                                        [&name](const HandedPackFile &file) { return SameName(file.name, name); });
        if (found == handed.end()) {
            const ValidationFailureReason reason =
                    SameName(name, "Stadium.pak")    ? ValidationFailureReason::StadiumPackMissing
                    : SameName(name, "packlist.dat") ? ValidationFailureReason::PacklistMissing
                                                      : ValidationFailureReason::InstalledPackMissing;
            return Result<AssetBytes>::Failure(HandedPackError(reason, name, "the pack is not in the Packs folder"));
        }
        AssetBytes bytes(static_cast<std::size_t>(found->size));
        if (!ReadHandedPackFile(*found, 0u, bytes.data(), bytes.size()))
            return Result<AssetBytes>::Failure(HandedPackError(ValidationFailureReason::AssetProviderFailed, name,
                                                               "the pack could not be read"));
        return Result<AssetBytes>::Success(std::move(bytes));
    });
}

}  // namespace forevertas
