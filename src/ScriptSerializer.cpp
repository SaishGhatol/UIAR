#include "ScriptSerializer.h"
#include "WinHelpers.h"
#include <fstream>
#include <sstream>

// ---------------------------------------------------------------------------
// The script file is written / read as UTF-8 (with BOM) so that window titles
// containing non-ASCII characters (CJK, Arabic, Cyrillic, etc.) round-trip
// correctly regardless of the system ANSI code page.
//
// std::wofstream on Windows uses the ANSI code page by default, which silently
// corrupts or drops characters outside the current locale.  Using the explicit
// WstrToUtf8 / Utf8ToWstr helpers avoids that entirely.
// ---------------------------------------------------------------------------

static constexpr const char* UTF8_BOM = "\xEF\xBB\xBF";

static std::wstring ActionTypeToString(ActionType t) {
    switch (t) {
    case ActionType::LeftClick: return L"LeftClick";
    default:                    return L"LeftClick";
    }
}
static ActionType StringToActionType(const std::wstring& s) {
    if (s == L"LeftClick") return ActionType::LeftClick;
    return ActionType::LeftClick;
}

// Write a key=value line to the UTF-8 ofstream.
static void WriteKvU8(std::ofstream& out,
                      const std::wstring& key,
                      const std::wstring& value) {
    out << WstrToUtf8(key) << '=' << WstrToUtf8(Escape(value)) << '\n';
}

static std::wstring RectToString(const RECT& rc) {
    return std::to_wstring(rc.left) + L"," + std::to_wstring(rc.top)  + L"," +
           std::to_wstring(rc.right)+ L"," + std::to_wstring(rc.bottom);
}
static RECT ParseRect(const std::wstring& s) {
    RECT rc{};
    const auto parts = Split(s, L',');
    if (parts.size() == 4) {
        rc.left   = _wtoi(parts[0].c_str());
        rc.top    = _wtoi(parts[1].c_str());
        rc.right  = _wtoi(parts[2].c_str());
        rc.bottom = _wtoi(parts[3].c_str());
    }
    return rc;
}

static std::wstring PointToString(const POINT& pt) {
    return std::to_wstring(pt.x) + L"," + std::to_wstring(pt.y);
}
static POINT ParsePoint(const std::wstring& s) {
    POINT pt{};
    const auto parts = Split(s, L',');
    if (parts.size() == 2) {
        pt.x = _wtoi(parts[0].c_str());
        pt.y = _wtoi(parts[1].c_str());
    }
    return pt;
}

// ---------------------------------------------------------------------------
// Save
// ---------------------------------------------------------------------------
bool ScriptSerializer::Save(const std::wstring& path,
                             const std::vector<Step>& steps) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    // UTF-8 BOM so text editors open the file correctly.
    out << UTF8_BOM;
    out << "UIR|4\n";  // version 4 = UTF-8 encoded
    out << "count=" << steps.size() << '\n';

    for (const auto& s : steps) {
        out << "[STEP]\n";
        WriteKvU8(out, L"type",               ActionTypeToString(s.type));
        WriteKvU8(out, L"windowTitle",         s.target.windowTitle);
        WriteKvU8(out, L"windowClass",         s.target.windowClass);
        WriteKvU8(out, L"processName",         s.target.processName);
        WriteKvU8(out, L"automationId",        s.target.automationId);
        WriteKvU8(out, L"name",                s.target.name);
        WriteKvU8(out, L"className",           s.target.className);
        WriteKvU8(out, L"controlType",         s.target.controlType);
        WriteKvU8(out, L"clickImagePath",      s.target.clickImagePath);
        WriteKvU8(out, L"fullScreenImagePath", s.target.fullScreenImagePath);
        WriteKvU8(out, L"elementImagePath",    s.target.elementImagePath);
        WriteKvU8(out, L"windowImagePath",     s.target.windowImagePath);
        WriteKvU8(out, L"xPath",               s.target.xPath);
        out << "pid=" << s.target.pid << '\n';
        WriteKvU8(out, L"screenRect",          RectToString(s.target.screenRect));
        WriteKvU8(out, L"windowRelativeRect",  RectToString(s.target.windowRelativeRect));
        WriteKvU8(out, L"clickPointScreen",    PointToString(s.target.clickPointScreen));
        WriteKvU8(out, L"clickPointWindow",    PointToString(s.target.clickPointWindow));
        WriteKvU8(out, L"clickOffset",         PointToString(s.target.clickOffset));

        // Use DoubleToWstr for locale-independent '.' decimal separator.
        // std::to_wstring uses the current locale which writes ',' on
        // European locales, making _wtof() read back 0.0 on those systems.
        WriteKvU8(out, L"clickAnchorX", DoubleToWstr(s.target.clickAnchorX));
        WriteKvU8(out, L"clickAnchorY", DoubleToWstr(s.target.clickAnchorY));

        std::wstring chain;
        for (size_t j = 0; j < s.target.parentChain.size(); ++j) {
            if (j) chain += L"|";
            chain += Escape(s.target.parentChain[j]);
        }
        out << "parentChain=" << WstrToUtf8(chain) << '\n';
        out << "[/STEP]\n";
    }
    return out.good();
}

// ---------------------------------------------------------------------------
// Load: accepts both the old wide-char format (UIR|3) and the new UTF-8
// format (UIR|4) for backward compatibility.
// ---------------------------------------------------------------------------
bool ScriptSerializer::Load(const std::wstring& path, std::vector<Step>& steps) {
    steps.clear();

    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    // Read the whole file as bytes.
    std::string raw((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (raw.empty()) return false;

    // Strip UTF-8 BOM if present.
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }

    // Split into lines and process.
    std::istringstream ss(raw);
    std::string lineU8;
    Step current{};
    bool inStep = false;

    auto parseLine = [&](const std::wstring& line) {
        if (line == L"[STEP]") {
            current = Step{};
            inStep  = true;
            return;
        }
        if (line == L"[/STEP]") {
            if (inStep) {
                // Back-compat: unify image path aliases.
                if (current.target.elementImagePath.empty())
                    current.target.elementImagePath = current.target.clickImagePath;
                if (current.target.windowImagePath.empty())
                    current.target.windowImagePath = current.target.fullScreenImagePath;
                steps.push_back(current);
            }
            inStep = false;
            return;
        }
        if (!inStep) return;

        const auto eq = line.find(L'=');
        if (eq == std::wstring::npos) return;

        const std::wstring key   = line.substr(0, eq);
        // Value: unescape AFTER extracting (Unescape handles our escape sequences).
        const std::wstring value = Unescape(line.substr(eq + 1));

        if      (key == L"type")               current.type = StringToActionType(value);
        else if (key == L"windowTitle")         current.target.windowTitle        = value;
        else if (key == L"windowClass")         current.target.windowClass        = value;
        else if (key == L"processName")         current.target.processName        = value;
        else if (key == L"automationId")        current.target.automationId       = value;
        else if (key == L"name")                current.target.name               = value;
        else if (key == L"className")           current.target.className          = value;
        else if (key == L"controlType")         current.target.controlType        = value;
        else if (key == L"clickImagePath")      current.target.clickImagePath     = value;
        else if (key == L"fullScreenImagePath") current.target.fullScreenImagePath= value;
        else if (key == L"elementImagePath")    current.target.elementImagePath   = value;
        else if (key == L"windowImagePath")     current.target.windowImagePath    = value;
        else if (key == L"xPath")               current.target.xPath              = value;
        else if (key == L"pid")                 current.target.pid = static_cast<DWORD>(_wtoi(value.c_str()));
        else if (key == L"fallbackImagePath")   current.target.clickImagePath     = value; // legacy
        else if (key == L"screenRect")          current.target.screenRect         = ParseRect(value);
        else if (key == L"windowRelativeRect")  current.target.windowRelativeRect = ParseRect(value);
        else if (key == L"clickPointScreen")    current.target.clickPointScreen   = ParsePoint(value);
        else if (key == L"clickPointWindow")    current.target.clickPointWindow   = ParsePoint(value);
        else if (key == L"clickOffset")         current.target.clickOffset        = ParsePoint(value);
        else if (key == L"clickAnchorX")        current.target.clickAnchorX       = _wtof(value.c_str());
        else if (key == L"clickAnchorY")        current.target.clickAnchorY       = _wtof(value.c_str());
        else if (key == L"parentChain") {
            current.target.parentChain.clear();
            // parentChain is stored already-escaped; split on unescaped '|'.
            for (auto& p : Split(value, L'|'))
                if (!p.empty())
                    current.target.parentChain.push_back(Unescape(p));
        }
    };

    while (std::getline(ss, lineU8)) {
        // Strip '\r' for Windows/Unix portability.
        if (!lineU8.empty() && lineU8.back() == '\r')
            lineU8.pop_back();
        if (lineU8.empty()) continue;

        // Convert line from UTF-8 to wstring and process.
        const std::wstring line = Trim(Utf8ToWstr(lineU8));
        if (!line.empty()) parseLine(line);
    }

    return true;
}
