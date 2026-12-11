#include <windows.h>
#include <winhttp.h>
#include "si-compat.h"
#include "si-reviewed-abi.h"
#include "../vendor/json.hpp"
#include <exception>
#include <string>
#include <string_view>
#include <unordered_map>

namespace
{
constexpr wchar_t Repository[] = L"/repos/winsiderss/systeminformer";
constexpr char DefinitionPath[] = "SystemInformer/SystemInformer.def";
constexpr unsigned FirstOrdinal = 1001;
constexpr unsigned LastOrdinal = 65535;
constexpr int OperationTimeoutMs = 5000;
constexpr ULONGLONG LookupTimeoutMs = 20000;

struct HttpHandle
{
    HINTERNET value;
    explicit HttpHandle(HINTERNET handle) : value(handle) {}
    ~HttpHandle()
    {
        if (value)
            WinHttpCloseHandle(value);
    }
    HttpHandle(const HttpHandle &) = delete;
    HttpHandle &operator=(const HttpHandle &) = delete;
};

std::wstring Widen(std::string_view ascii)
{
    return std::wstring(ascii.begin(), ascii.end());
}

template <typename Char>
bool IsHex(std::basic_string_view<Char> value, size_t length)
{
    if (value.size() != length)
        return false;
    for (Char ch : value)
    {
        if (!(ch >= '0' && ch <= '9') && !(ch >= 'a' && ch <= 'f') &&
            !(ch >= 'A' && ch <= 'F'))
            return false;
    }
    return true;
}

bool NetworkError(std::wstring &error, const wchar_t *operation)
{
    const DWORD code = GetLastError();
    error = std::wstring(L"Could not ") + operation + L" (Windows error " +
            std::to_wstring(code) + L").";
    return false;
}

bool Get(HINTERNET connection, const std::wstring &path, const wchar_t *accept,
         size_t limit, ULONGLONG started, std::string &body, std::wstring &error)
{
    HttpHandle request(WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE));
    if (!request.value)
        return NetworkError(error, L"open the upstream GitHub request");

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy,
                          sizeof(redirectPolicy)))
        return NetworkError(error, L"configure the upstream GitHub request");

    const std::wstring headers = std::wstring(L"Accept: ") + accept + L"\r\n";
    if (GetTickCount64() - started >= LookupTimeoutMs)
    {
        error = L"The upstream GitHub lookup timed out.";
        return false;
    }
    if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        return NetworkError(error, L"contact upstream GitHub");

    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return NetworkError(error, L"read the upstream GitHub response status");
    if (status != 200)
    {
        error = L"Upstream GitHub returned HTTP " + std::to_wstring(status) + L".";
        return false;
    }

    body.clear();
    char buffer[8192];
    for (;;)
    {
        if (GetTickCount64() - started >= LookupTimeoutMs)
        {
            error = L"The upstream GitHub lookup timed out.";
            return false;
        }
        DWORD received = 0;
        if (!WinHttpReadData(request.value, buffer, sizeof(buffer), &received))
            return NetworkError(error, L"read the upstream GitHub response");
        if (!received)
            return true;
        if (received > limit - body.size())
        {
            error = L"The upstream GitHub response was larger than expected.";
            return false;
        }
        body.append(buffer, received);
    }
}

using BlobMap = std::unordered_map<std::string, std::string>;

bool CollectBlobs(const std::string &body, BlobMap &blobs, std::wstring &error)
{
    using nlohmann::json;
    // The response is a shallow object containing a single array of records.
    // Abort a malformed deep document rather than recursing through it.
    const auto root = json::parse(body, [](int depth, json::parse_event_t, json &) {
        if (depth > 8)
            throw std::exception();
        return true;
    }, false);
    if (root.is_object())
    {
        const auto truncated = root.find("truncated");
        const auto tree = root.find("tree");
        if (truncated != root.end() && truncated->is_boolean() && !truncated->get<bool>() &&
            tree != root.end() && tree->is_array())
        {
            for (const auto &entry : *tree)
            {
                const auto type = entry.find("type");
                if (!entry.is_object() || type == entry.end() || !type->is_string())
                {
                    error = L"Upstream GitHub returned an invalid source tree.";
                    return false;
                }
                if (*type != "blob")
                    continue;
                const auto path = entry.find("path");
                const auto sha = entry.find("sha");
                if (path == entry.end() || !path->is_string() || sha == entry.end() ||
                    !sha->is_string() || !IsHex<char>(sha->get_ref<const std::string &>(), 40) ||
                    !blobs.emplace(path->get_ref<const std::string &>(),
                                   sha->get_ref<const std::string &>()).second)
                {
                    error = L"Upstream GitHub returned an invalid source tree.";
                    return false;
                }
            }
            if (blobs.find(DefinitionPath) != blobs.end())
                return true;
        }
    }
    error = L"Upstream GitHub did not return a complete System Informer source tree.";
    return false;
}

bool IsCompatibleHeader(const SiAbiFile& file, std::string_view actual)
{
    if (actual == file.sha)
        return true;
    for (const auto& reviewed : SiReviewedAbi::HeaderChanges)
        if (std::string_view(file.path) == reviewed.path &&
            std::string_view(file.sha) == reviewed.baseline && actual == reviewed.compatible)
            return true;
    return false;
}

bool IsIdentifier(std::string_view value)
{
    if (value.empty() || (value.front() >= '0' && value.front() <= '9'))
        return false;
    for (char ch : value)
    {
        if (!(ch >= 'A' && ch <= 'Z') && !(ch >= 'a' && ch <= 'z') &&
            !(ch >= '0' && ch <= '9') && ch != '_')
            return false;
    }
    return true;
}

bool ParseDefinition(std::string_view body, unsigned *ordinals, unsigned *exportCount,
                     std::wstring &error)
{
    // Mirror ExportDefinitions' sequential numbering for the upstream format we
    // know. Reject aliases, explicit ordinals and unknown syntax rather than
    // guess what an unsupported format would emit.
    bool header = false;
    const auto invalid = [&error] {
        error = L"The upstream export definition is not in the expected format.";
        return false;
    };
    unsigned next = FirstOrdinal;
    std::unordered_map<std::string_view, unsigned> functions;
    while (!body.empty())
    {
        const auto newline = body.find('\n');
        auto line = body.substr(0, newline);
        body.remove_prefix(newline == std::string_view::npos ? body.size() : newline + 1);
        const auto end = line.find_last_not_of(" \t\r");
        if (end == std::string_view::npos)
            continue;
        line = line.substr(0, end + 1);
        if (line.front() == ';')
            continue;
        if (!header && line == "EXPORTS")
        {
            header = true;
            continue;
        }
        if (!header || line.substr(0, 4) != "    " || next > LastOrdinal)
            return invalid();
        line.remove_prefix(4);
        const auto space = line.find(' ');
        const auto name = line.substr(0, space);
        const bool data = space != std::string_view::npos;
        if (!IsIdentifier(name) || (data && line.substr(space) != " DATA") ||
            !functions.emplace(name, data ? 0u : next).second)
            return invalid();
        ++next;
    }
    if (!header || next == FirstOrdinal)
        return invalid();

    for (size_t i = 0; i != SiImportCount; ++i)
    {
        const auto found = functions.find(SiImports[i].name);
        if (found == functions.end() || !found->second)
        {
            error = L"The upstream build no longer exports the required function " +
                    Widen(SiImports[i].name) + L".";
            return false;
        }
        ordinals[i] = found->second;
    }
    *exportCount = next - FirstOrdinal;
    return true;
}
} // namespace

bool SiDiscoverOrdinals(const wchar_t *revision, unsigned *ordinals, unsigned *exportCount,
                        std::wstring &error)
{
    try
    {
        const std::wstring_view commit = revision ? revision : L"";
        if ((!IsHex<wchar_t>(commit, 8) && !IsHex<wchar_t>(commit, 40)) ||
            !SiAbiFileCount || !SiImportCount || !ordinals || !exportCount)
        {
            error = L"This build does not provide a usable upstream revision or compatibility table.";
            return false;
        }
        const auto started = GetTickCount64();
        HttpHandle session(WinHttpOpen(L"System Informer plugin compatibility/1.0",
                                      WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.value ||
            !WinHttpSetTimeouts(session.value, OperationTimeoutMs, OperationTimeoutMs,
                                OperationTimeoutMs, OperationTimeoutMs))
            return NetworkError(error, L"start the upstream GitHub lookup");

        HttpHandle connection(WinHttpConnect(session.value, L"api.github.com",
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection.value)
            return NetworkError(error, L"connect to upstream GitHub");

        std::string body;
        BlobMap blobs;
        const auto treePath = std::wstring(Repository) + L"/git/trees/" + std::wstring(commit) +
                              L"?recursive=1";
        if (!Get(connection.value, treePath, L"application/vnd.github+json",
                 8u * 1024u * 1024u, started, body, error) ||
            !CollectBlobs(body, blobs, error))
            return false;

        for (size_t i = 0; i != SiAbiFileCount; ++i)
        {
            const auto &file = SiAbiFiles[i];
            const auto found = blobs.find(file.path);
            if (found == blobs.end() || !IsCompatibleHeader(file, found->second))
            {
                error = L"The new host may have changed the plugin interface (" + Widen(file.path) +
                        L"). Install a plugin build that supports this System Informer release.";
                return false;
            }
        }

        // Fetch by the exact Git blob ID returned by the same tree request used
        // for the ABI checks, not by a second resolution of the short revision.
        const auto definition = std::wstring(Repository) + L"/git/blobs/" +
                                Widen(blobs.at(DefinitionPath));
        return Get(connection.value, definition, L"application/vnd.github.raw+json",
                   512u * 1024u, started, body, error) &&
               ParseDefinition(body, ordinals, exportCount, error);
    }
    catch (const std::exception &)
    {
        error = L"The upstream compatibility data could not be processed.";
        return false;
    }
}
