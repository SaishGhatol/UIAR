#include "UiaContext.h"

// CLSID_CUIAutomation8 ships with Windows 8+ (UIAutomationClient.h).
// We define it manually so the project compiles on older SDKs too.
// The GUID value is taken from the Windows SDK headers.
static const CLSID CLSID_CUIAutomation8_local = {
    0xe22ad333, 0xb25f, 0x460c,
    { 0x83, 0xd0, 0x0b, 0x09, 0x16, 0x91, 0x35, 0x44 }
};

UiaContext::~UiaContext() {
    automation2_.Reset();
    automation_.Reset();
    if (comInitialized_) {
        CoUninitialize();
        comInitialized_ = false;
    }
}

bool UiaContext::Init() {
    if (automation_) return true;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hr))              comInitialized_ = true;
    else if (hr != RPC_E_CHANGED_MODE) return false;

    // Prefer CLSID_CUIAutomation8 (Win8+, IUIAutomation2) for better
    // performance: FindAllBuildCache, GetFocusedElement, etc.
    hr = CoCreateInstance(CLSID_CUIAutomation8_local, nullptr,
                          CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(automation2_.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr) && automation2_) {
        // IUIAutomation2 is a superset of IUIAutomation — QI directly.
        hr = automation2_.As(&automation_);
        if (SUCCEEDED(hr) && automation_) return true;
        automation2_.Reset();
    }

    // Fall back to the original CLSID_CUIAutomation (UIA v1, all versions).
    hr = CoCreateInstance(CLSID_CUIAutomation, nullptr,
                          CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(automation_.ReleaseAndGetAddressOf()));
    if (FAILED(hr) || !automation_) {
        if (comInitialized_) { CoUninitialize(); comInitialized_ = false; }
        return false;
    }
    return true;
}
