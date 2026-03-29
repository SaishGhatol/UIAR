#pragma once
#include "Model.h"
#include "UiaContext.h"
#include <string>
#include <uiautomation.h>
#include <wrl/client.h>

std::wstring GetElementCurrentString(BSTR bstr);
std::wstring ControlTypeToString(LONG ct);

// Build a full Locator from the element under pt, including the xPath tree
// path from window root to element.  Call from a worker thread only.
bool BuildLocatorFromPoint(UiaContext& ctx, POINT pt, Locator& out);

// Hook-thread-safe variant: no sleeps, no parent-chain or xPath walk.
// Returns only bounding rect in out.screenRect.
bool BuildHoverLocatorFromPoint(UiaContext& ctx, POINT pt, Locator& out);
