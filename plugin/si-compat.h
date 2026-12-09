#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <string>

struct SiImport
{
    const char* name;
    void** slot;
    unsigned baselineOrdinal;
};
extern const SiImport SiImports[];
extern const size_t SiImportCount;

struct SiAbiFile
{
    const char* path;
    const char* sha;
};
extern const SiAbiFile SiAbiFiles[];
extern const size_t SiAbiFileCount;

bool SiDiscoverOrdinals(const wchar_t* revision, unsigned* ordinals, unsigned* exportCount,
                        std::wstring& error);

extern "C" {
#endif

// Called before the plugin uses any System Informer imports. Returns FALSE
// when this launch must remain inactive, including while discovery is pending.
BOOL SiCompatInitialize(HINSTANCE module);

// Record an actual initialization attempt and check the previous attempt.
BOOL SiCompatRapidRetry(void);

// Show only outside the loader lock, from the host's main-window callback.
BOOL SiCompatConfirmRetry(void);

// Reapply saved settings when registration is delayed until the prompt.
void SiCompatConvertIgnoredSettings(void);

#ifdef __cplusplus
}
#endif
