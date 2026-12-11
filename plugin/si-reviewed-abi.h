#pragma once

// From upstream 25572e34 to d6fcff54, two SDK headers gained unrelated
// declarations and a single new export was inserted. No existing SDK
// declarations were modified. Keep both sides tied to the reviewed blobs.
namespace SiReviewedAbi
{
inline constexpr wchar_t BaselineRevision[] = L"25572e34946cda6ec0b58fcfc23278028e51cdba";
inline constexpr wchar_t CompatibleRevision[] = L"d6fcff543b6401fa6f788717306018b0628fef18";
inline constexpr unsigned InsertedOrdinal = 1020; // PhCreateKsiPlatformSupportString
inline constexpr unsigned CompatibleExportCount = 1417;

struct HeaderChange
{
    const char* path;
    const char* baseline;
    const char* compatible;
};

inline constexpr HeaderChange HeaderChanges[] = {
    {"phlib/include/mapimg.h",
     "b6dba26fa1e0ce3ff4dff77917e2f192efd86037", "e5c6a52ea7c8538156d3cd2efca19f2d762eaace"},
    {"SystemInformer/include/appsup.h",
     "7cc3a294fa1cb3f9ebb9570dca90ed81c469f9e0", "9ff85a35c7979174c5e63cde4a2699950ce07218"},
};
} // namespace SiReviewedAbi
