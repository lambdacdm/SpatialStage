#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "dsp/room_asset_registry.h"

namespace spatial::platform {

namespace {

void registerRCDATA(HMODULE hMod, WORD resId, assets::RoomAssetId assetId) noexcept {
    HRSRC hRes = FindResourceW(hMod, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10)); // RT_RCDATA
    if (!hRes) return;
    HGLOBAL hMem = LoadResource(hMod, hRes);
    if (!hMem) return;
    const DWORD sz = SizeofResource(hMod, hRes);
    const void* ptr = LockResource(hMem);
    if (ptr && sz > 0) {
        assets::registerBlob(assetId, static_cast<const uint8_t*>(ptr), static_cast<size_t>(sz));
    }
}

struct Win32DspAssetBootstrap {
    Win32DspAssetBootstrap() noexcept {
        HMODULE hMod = nullptr;
        if (!GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&registerRCDATA), &hMod)) {
            hMod = GetModuleHandleW(nullptr);
        }
        registerRCDATA(hMod, 402, assets::RoomAssetId::Cinema48k);
        registerRCDATA(hMod, 403, assets::RoomAssetId::Concert48k);
    }
};

const Win32DspAssetBootstrap g_win32DspAssetBootstrap{};

}  // namespace

}  // namespace spatial::platform
