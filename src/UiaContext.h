#pragma once
#include <windows.h>
#include <uiautomation.h>
#include <wrl/client.h>

class UiaContext {
public:
    UiaContext() = default;
    ~UiaContext();

    bool Init();

    // Returns the base IUIAutomation interface (always non-null after Init).
    IUIAutomation* Get()  const { return automation_.Get(); }

    // Returns IUIAutomation2 if available (Windows 8+), nullptr otherwise.
    // Use for FindAllBuildCache, GetFocusedElement, etc.
    IUIAutomation2* Get2() const { return automation2_.Get(); }

private:
    Microsoft::WRL::ComPtr<IUIAutomation>  automation_;
    Microsoft::WRL::ComPtr<IUIAutomation2> automation2_;
    bool comInitialized_ = false;
};
