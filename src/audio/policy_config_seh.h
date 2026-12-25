#pragma once

#include <windows.h>
#include <inspectable.h>
#include <mmdeviceapi.h>
#include <winstring.h>

#include <cstring>

namespace spatial {

inline constexpr GUID kIidAudioPolicy21H2 = {
    0xab3d4648, 0xe242, 0x459f, {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}
};
inline constexpr GUID kIidAudioPolicyDownlevel = {
    0x2a59116d, 0x6c4f, 0x45e0, {0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58}
};

struct IAudioPolicyConfigFactoryVtbl : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE __v06() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v07() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v08() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v09() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v10() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v11() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v12() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v13() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v14() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v15() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v16() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v17() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v18() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v19() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v20() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v21() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v22() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v23() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v24() = 0;
    // Slot 25
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING deviceId) = 0;
    // Slot 26
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING* deviceId) = 0;
    // Slot 27
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;
};

struct PolicySehResult {
    HRESULT hr = E_FAIL;
    bool faulted = false;
    DWORD exceptionCode = 0;
};

// Plain-POD __declspec(noinline) SEH wrappers (strictly zero C++ object unwinding -> safe under MSVC /EHsc!).
// Protects against future Windows updates shifting undocumented vtable slots 25/26.
__declspec(noinline) inline PolicySehResult sehSetPersistedEndpoint(
    IAudioPolicyConfigFactoryVtbl* factory,
    DWORD processId,
    EDataFlow flow,
    ERole role,
    HSTRING deviceId) noexcept {
    PolicySehResult res{};
    if (!factory) {
        res.hr = E_POINTER;
        return res;
    }
    __try {
        res.hr = factory->SetPersistedDefaultAudioEndpoint(processId, flow, role, deviceId);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        res.faulted = true;
        res.exceptionCode = GetExceptionCode();
        res.hr = E_FAIL;
    }
    return res;
}

__declspec(noinline) inline PolicySehResult sehGetPersistedEndpoint(
    IAudioPolicyConfigFactoryVtbl* factory,
    DWORD processId,
    EDataFlow flow,
    ERole role,
    wchar_t* outBuf,
    size_t outBufChars) noexcept {
    PolicySehResult res{};
    if (outBuf && outBufChars > 0) outBuf[0] = L'\0';
    if (!factory) {
        res.hr = E_POINTER;
        return res;
    }
    HSTRING hDev = nullptr;
    __try {
        res.hr = factory->GetPersistedDefaultAudioEndpoint(processId, flow, role, &hDev);
        if (SUCCEEDED(res.hr) && hDev) {
            UINT32 len = 0;
            const wchar_t* raw = WindowsGetStringRawBuffer(hDev, &len);
            if (raw && len > 0 && outBuf && outBufChars > 1) {
                if (len < outBufChars) {
                    std::memcpy(outBuf, raw, sizeof(wchar_t) * len);
                    outBuf[len] = L'\0';
                } else {
                    res.hr = E_INVALIDARG;
                }
            }
            WindowsDeleteString(hDev);
            hDev = nullptr;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        res.faulted = true;
        res.exceptionCode = GetExceptionCode();
        res.hr = E_FAIL;
        if (outBuf && outBufChars > 0) outBuf[0] = L'\0';
    }
    return res;
}

}  // namespace spatial
