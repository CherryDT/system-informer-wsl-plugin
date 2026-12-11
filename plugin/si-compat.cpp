#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include "si-compat.h"
#include "si-identity.h"
#include "si-reviewed-abi.h"
#include "SiBaseline.inc"

// MSVC's SDK declarations use dllimport. Supply those import slots locally,
// instead of linking a SystemInformer.lib that hard-codes PE ordinals.
extern "C" {
#define SI_IMPORT(name, ordinal) void* __imp_##name;
#include "si-imports.inc"
#undef SI_IMPORT
}
const SiImport SiImports[] = {
#define SI_IMPORT(name, ordinal) { #name, &__imp_##name, ordinal },
#include "si-imports.inc"
#undef SI_IMPORT
};
const size_t SiImportCount = ARRAYSIZE(SiImports);
const SiAbiFile SiAbiFiles[] = {
#include "SiAbiFiles.inc"
};
const size_t SiAbiFileCount = ARRAYSIZE(SiAbiFiles);

namespace
{
constexpr wchar_t RegistryPath[] = L"Software\\Trapp Innovations\\System Informer Plugins\\" SI_PLUGIN_KEY;
constexpr unsigned OrdinalBase = 1001;
constexpr unsigned CacheFormat = 1;

struct HostIdentity
{
    wchar_t revision[41];
    DWORD stamp;
    DWORD size;
};
struct CachedImport
{
    unsigned baseline;
    unsigned resolved;
};
struct Cache
{
    unsigned format;
    wchar_t baseline[41];
    HostIdentity host;
    unsigned exportCount;
    CachedImport imports[ARRAYSIZE(SiImports)];
};
struct Image
{
    HMODULE module;
    const IMAGE_NT_HEADERS64* headers;
    const IMAGE_EXPORT_DIRECTORY* exports;
    HostIdentity identity;
};
struct DiscoveryRequest
{
    HMODULE module;
    HKEY hive;
    Image image;
};
DiscoveryRequest Request;

bool IsRevision(const wchar_t* text, size_t length)
{
    if (length != 8 && length != 40)
        return false;
    for (size_t i = 0; i < length; ++i)
        if (!((text[i] >= L'0' && text[i] <= L'9') ||
              (text[i] >= L'a' && text[i] <= L'f') ||
              (text[i] >= L'A' && text[i] <= L'F')))
            return false;
    return true;
}

bool Contains(DWORD imageSize, DWORD rva, size_t bytes)
{
    return rva < imageSize && bytes <= imageSize - rva;
}

bool ReadHost(Image& image)
{
    image.module = GetModuleHandleW(nullptr);
    if (!image.module)
        return false;
    const auto* base = reinterpret_cast<const BYTE*>(image.module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < static_cast<LONG>(sizeof(*dos)) || dos->e_lfanew > 0x10000)
        return false;
    image.headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto& hdr = *image.headers;
    if (hdr.Signature != IMAGE_NT_SIGNATURE || hdr.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        hdr.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        hdr.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
        return false;
    image.identity.size = hdr.OptionalHeader.SizeOfImage;
    image.identity.stamp = hdr.FileHeader.TimeDateStamp;
    const auto& exports = hdr.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (exports.Size < sizeof(IMAGE_EXPORT_DIRECTORY) ||
        !Contains(image.identity.size, exports.VirtualAddress, exports.Size))
        return false;
    image.exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + exports.VirtualAddress);
    if (image.exports->Base != OrdinalBase || image.exports->NumberOfFunctions > 0x10000 - OrdinalBase ||
        !Contains(image.identity.size, image.exports->AddressOfFunctions,
                  size_t(image.exports->NumberOfFunctions) * sizeof(DWORD)))
        return false;

    const HRSRC res = FindResourceW(image.module, MAKEINTRESOURCEW(1), RT_VERSION);
    const HGLOBAL data = res ? LoadResource(image.module, res) : nullptr;
    const void* version = data ? LockResource(data) : nullptr;
    struct Language { WORD language; WORD codePage; };
    void* translations = nullptr;
    UINT bytes = 0;
    if (!version || !VerQueryValueW(version, L"\\VarFileInfo\\Translation", &translations, &bytes) ||
        bytes < sizeof(Language))
        return false;
    const auto* table = static_cast<const Language*>(translations);
    for (size_t i = 0; i < bytes / sizeof(Language); ++i)
    {
        wchar_t query[64];
        swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\Comments",
                   unsigned(table[i].language), unsigned(table[i].codePage));
        void* value = nullptr;
        UINT chars = 0;
        if (VerQueryValueW(version, query, &value, &chars) && chars >= 1 && chars <= 41)
        {
            const auto* text = static_cast<const wchar_t*>(value);
            if (text[chars - 1] == L'\0' && IsRevision(text, chars - 1))
            {
                memcpy(image.identity.revision, text, chars * sizeof(wchar_t));
                return true;
            }
        }
    }
    return false;
}

bool Resolve(const Image& image, const Cache& cache, bool install)
{
    if (cache.exportCount != image.exports->NumberOfFunctions)
        return false;
    const auto* base = reinterpret_cast<const BYTE*>(image.module);
    const auto* functions = reinterpret_cast<const DWORD*>(base + image.exports->AddressOfFunctions);
    const auto& exportRange = image.headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const auto* sections = IMAGE_FIRST_SECTION(image.headers);
    void* addresses[ARRAYSIZE(SiImports)]{};
    for (size_t i = 0; i < SiImportCount; ++i)
    {
        const auto& entry = cache.imports[i];
        if (entry.baseline != SiImports[i].baselineOrdinal ||
            entry.resolved < OrdinalBase || entry.resolved - OrdinalBase >= cache.exportCount)
            return false;
        const DWORD rva = functions[entry.resolved - OrdinalBase];
        if (!rva || !Contains(image.identity.size, rva, 1) ||
            (rva >= exportRange.VirtualAddress && rva - exportRange.VirtualAddress < exportRange.Size))
            return false; // Do not accept holes, forwarded exports, or foreign addresses.
        bool executable = false;
        for (WORD j = 0; j < image.headers->FileHeader.NumberOfSections; ++j)
        {
            const auto& section = sections[j];
            if (rva >= section.VirtualAddress && rva - section.VirtualAddress < section.Misc.VirtualSize &&
                (section.Characteristics & IMAGE_SCN_MEM_EXECUTE))
                executable = true;
        }
        if (!executable)
            return false;
        addresses[i] = const_cast<BYTE*>(base + rva);
    }
    if (install)
        for (size_t i = 0; i < SiImportCount; ++i)
            *SiImports[i].slot = addresses[i];
    return true;
}

HKEY CacheHive()
{
    // Do not let an unelevated process choose the ordinals used by an elevated
    // System Informer. The elevated cache must inherit the HKLM software ACL.
    HANDLE token = nullptr;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return HKEY_LOCAL_MACHINE;
    const BOOL success = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return success && !elevation.TokenIsElevated ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
}

bool ReadCache(HKEY hive, const Image& image, Cache& cache)
{
    DWORD size = sizeof(cache);
    constexpr wchar_t baseline[] = SI_BASELINE_REVISION;
    return RegGetValueW(hive, RegistryPath, L"Host exports v1", RRF_RT_REG_BINARY,
                        nullptr, &cache, &size) == ERROR_SUCCESS &&
           size == sizeof(cache) && cache.format == CacheFormat &&
           !memcmp(cache.baseline, baseline, sizeof(baseline)) &&
           !memcmp(&cache.host, &image.identity, sizeof(HostIdentity));
}

bool WriteCache(HKEY hive, const Cache& cache)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(hive, RegistryPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS)
        return false;
    const auto result = RegSetValueExW(key, L"Host exports v1", 0, REG_BINARY,
                                      reinterpret_cast<const BYTE*>(&cache), sizeof(cache));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

void Warn(const wchar_t* reason)
{
    wchar_t message[768];
    _snwprintf_s(message, _TRUNCATE,
                 SI_PLUGIN_TITLE L" was not loaded. System Informer can continue without it.\n\n%ls",
                 reason);
    MessageBoxW(nullptr, message, SI_PLUGIN_TITLE, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

void Discover(const DiscoveryRequest& request)
{
    if (!request.image.identity.revision[0])
    {
        Warn(L"The executable does not identify a supported upstream source revision.");
        return;
    }
    MessageBoxW(nullptr,
        SI_PLUGIN_TITLE L" needs compatibility data for this System Informer build. "
        L"It will download the export list from System Informer's upstream GitHub repository.\n\n"
        L"System Informer can continue without the plugin while the check runs.",
        SI_PLUGIN_TITLE, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);

    Cache cache{};
    cache.format = CacheFormat;
    wcscpy_s(cache.baseline, SI_BASELINE_REVISION);
    cache.host = request.image.identity;
    unsigned ordinals[ARRAYSIZE(SiImports)]{};
    std::wstring error;
    if (!SiDiscoverOrdinals(cache.host.revision, ordinals, &cache.exportCount, error))
    {
        Warn(error.empty() ? L"Could not verify the upstream plugin interface." : error.c_str());
        return;
    }
    for (size_t i = 0; i < SiImportCount; ++i)
        cache.imports[i] = {SiImports[i].baselineOrdinal, ordinals[i]};
    if (!Resolve(request.image, cache, false))
    {
        Warn(L"The installed executable's exports do not match the upstream export list.");
        return;
    }
    if (!WriteCache(request.hive, cache))
    {
        Warn(L"Could not save the verified export list. The plugin will retry on the next launch.");
        return;
    }
    MessageBoxW(nullptr,
        SI_PLUGIN_TITLE L" downloaded and verified the compatibility data.\n\n"
        L"Exit and restart System Informer to use the plugin.",
        SI_PLUGIN_TITLE, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

DWORD WINAPI DiscoveryThread(void* parameter)
{
    const auto& request = *static_cast<const DiscoveryRequest*>(parameter);
    try
    {
        Discover(request);
    }
    catch (...)
    {
        Warn(L"An error prevented verification of the upstream plugin interface.");
    }
    FreeLibraryAndExitThread(request.module, 0);
}

void StartDiscovery(HINSTANCE module, const Image& image, HKEY hive)
{
    // Starting a worker without waiting is safe here. It cannot run until
    // process attach releases the loader lock. Retain the DLL for its lifetime.
    HMODULE reference = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(module), &reference))
        return;
    Request = {reference, hive, image};
    const HANDLE thread = CreateThread(nullptr, 0, DiscoveryThread, &Request, 0, nullptr);
    if (thread)
        CloseHandle(thread);
    // If worker creation fails leave the extra reference alone until process
    // exit rather than calling FreeLibrary while under the loader lock.
}
}

BOOL SiCompatInitialize(HINSTANCE module)
{
    Image image{};
    const HKEY hive = CacheHive();
    if (ReadHost(image))
    {
        Cache cache{};
        constexpr wchar_t baseline[] = SI_BASELINE_REVISION;
        const size_t revisionLength = wcslen(image.identity.revision);
        const bool baselineHost = _wcsnicmp(image.identity.revision, baseline, revisionLength) == 0;
        const bool reviewedHost =
            wcscmp(baseline, SiReviewedAbi::BaselineRevision) == 0 &&
            _wcsnicmp(image.identity.revision, SiReviewedAbi::CompatibleRevision, revisionLength) == 0;
        if (baselineHost || reviewedHost)
        {
            cache.exportCount = reviewedHost ? SiReviewedAbi::CompatibleExportCount : SI_BASELINE_EXPORT_COUNT;
            for (size_t i = 0; i < SiImportCount; ++i)
            {
                const auto ordinal = SiImports[i].baselineOrdinal;
                cache.imports[i] = {ordinal, ordinal + unsigned(reviewedHost && ordinal >= SiReviewedAbi::InsertedOrdinal)};
            }
            if (Resolve(image, cache, true))
                return TRUE;
        }
        if (ReadCache(hive, image, cache) && Resolve(image, cache, true))
            return TRUE;
    }
    StartDiscovery(module, image, hive);
    return FALSE;
}

BOOL SiCompatRapidRetry(void)
{
    FILETIME nowFile{};
    GetSystemTimeAsFileTime(&nowFile);
    const uint64_t now = (uint64_t(nowFile.dwHighDateTime) << 32) | nowFile.dwLowDateTime;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RegistryPath, 0, nullptr, 0,
                        KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return FALSE;
    uint64_t previous = 0;
    DWORD size = sizeof(previous);
    const bool found = RegGetValueW(key, nullptr, L"Last initialization", RRF_RT_REG_QWORD,
                                   nullptr, &previous, &size) == ERROR_SUCCESS;
    RegSetValueExW(key, L"Last initialization", 0, REG_QWORD,
                   reinterpret_cast<const BYTE*>(&now), sizeof(now));
    RegCloseKey(key);
    return found && now >= previous && now - previous <= 50000000;
}

BOOL SiCompatConfirmRetry(void)
{
    return MessageBoxW(nullptr,
        SI_PLUGIN_TITLE L" was initialized twice within five seconds. The previous launch may have crashed.\n\n"
        L"Load the plugin this time? Choose No to skip it.",
        SI_PLUGIN_TITLE, MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING | MB_SETFOREGROUND) == IDYES;
}

void SiCompatConvertIgnoredSettings(void)
{
    // Unlike the other host APIs, this declaration is not dllimport.
    reinterpret_cast<void (NTAPI*)()>(__imp_PhConvertIgnoredSettings)();
}
