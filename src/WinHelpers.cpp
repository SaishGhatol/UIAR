#include "WinHelpers.h"

#include <psapi.h>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <vector>
#include <cwctype>
#include <algorithm>
#include <cstdlib>

#pragma comment(lib, "Psapi.lib")

std::wstring GetWindowTextString(HWND hwnd) {
    if (!IsWindow(hwnd)) return L"";
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return L"";
    std::wstring text(static_cast<size_t>(len + 1), L'\0');
    const int written = GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<size_t>(written));
    return text;
}

std::wstring GetClassNameString(HWND hwnd) {
    if (!IsWindow(hwnd)) return L"";
    wchar_t buf[256]{};
    const int len = GetClassNameW(hwnd, buf, static_cast<int>(std::size(buf)));
    return len > 0 ? std::wstring(buf, buf + len) : L"";
}

std::wstring GetProcessName(HWND hwnd) {
    if (!IsWindow(hwnd)) return L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return L"";

    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!h) return L"";
        wchar_t name[MAX_PATH]{};
        std::wstring result;
        if (GetModuleBaseNameW(h, nullptr, name, MAX_PATH) > 0) result = name;
        CloseHandle(h);
        return result;
    }

    wchar_t fullPath[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::wstring result;
    if (QueryFullProcessImageNameW(h, 0, fullPath, &sz)) {
        std::wstring full(fullPath, sz);
        const auto pos = full.rfind(L'\\');
        result = (pos != std::wstring::npos) ? full.substr(pos + 1) : full;
    }
    CloseHandle(h);
    return result;
}

RECT ToWindowRelativeRect(HWND hwnd, const RECT& screenRect) {
    RECT rel{};
    if (!IsWindow(hwnd)) return rel;
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return rel;
    RECT sr    = NormalizeRect(screenRect);
    rel.left   = sr.left   - wr.left;
    rel.top    = sr.top    - wr.top;
    rel.right  = sr.right  - wr.left;
    rel.bottom = sr.bottom - wr.top;
    return rel;
}

RECT NormalizeRect(const RECT& rc) {
    RECT n = rc;
    if (n.left > n.right)  std::swap(n.left,  n.right);
    if (n.top  > n.bottom) std::swap(n.top,   n.bottom);
    return n;
}

POINT RectCenter(const RECT& rc) {
    const RECT n = NormalizeRect(rc);
    POINT pt{};
    pt.x = n.left + (n.right  - n.left) / 2;
    pt.y = n.top  + (n.bottom - n.top)  / 2;
    return pt;
}

bool IsPointInsideRect(const RECT& rc, POINT pt) {
    const RECT n = NormalizeRect(rc);
    return pt.x >= n.left && pt.x < n.right && pt.y >= n.top && pt.y < n.bottom;
}

bool IsWindowOrDescendant(HWND root, HWND candidate) {
    if (!IsWindow(root) || !IsWindow(candidate)) return false;
    for (HWND cur = candidate; cur; cur = GetParent(cur)) {
        if (cur == root) return true;
    }
    return false;
}

bool IsTopLevelWindowAtPoint(HWND expectedRoot, POINT pt) {
    if (!IsWindow(expectedRoot)) return false;
    HWND hit = WindowFromPoint(pt);
    if (!hit) return false;
    HWND top = GetAncestor(hit, GA_ROOT);
    return top == GetAncestor(expectedRoot, GA_ROOT);
}

bool WaitForStableRect(HWND hwnd, const RECT& expectedRect, DWORD stableMs, int tolerancePx) {
    if (!IsWindow(hwnd)) return false;
    const RECT exp = NormalizeRect(expectedRect);
    ULONGLONG stableStart = 0;
    const ULONGLONG deadline = GetTickCount64() + 1500;

    while (GetTickCount64() < deadline) {
        RECT wr{};
        if (!GetWindowRect(hwnd, &wr)) return false;
        const bool stable =
            std::abs(wr.left   - exp.left)   <= tolerancePx &&
            std::abs(wr.top    - exp.top)    <= tolerancePx &&
            std::abs(wr.right  - exp.right)  <= tolerancePx &&
            std::abs(wr.bottom - exp.bottom) <= tolerancePx;

        if (stable) {
            if (!stableStart) stableStart = GetTickCount64();
            if (GetTickCount64() - stableStart >= stableMs) return true;
        } else {
            stableStart = 0;
        }
        SleepMs(50);
    }
    return false;
}

bool BringWindowToFront(HWND hwnd) {
    if (!IsWindow(hwnd)) return false;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else                ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    HWND fgWnd = GetForegroundWindow();
    if (fgWnd == hwnd) return true;

    const DWORD fgTid = fgWnd ? GetWindowThreadProcessId(fgWnd, nullptr) : 0;
    const DWORD myTid = GetCurrentThreadId();
    bool attached = false;
    if (fgTid && fgTid != myTid)
        attached = AttachThreadInput(myTid, fgTid, TRUE) != FALSE;

    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    if (attached) AttachThreadInput(myTid, fgTid, FALSE);
    if (GetForegroundWindow() == hwnd) return true;

    INPUT ki{};
    ki.type       = INPUT_KEYBOARD;
    ki.ki.wVk     = VK_MENU;
    ki.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    SendInput(1, &ki, sizeof(INPUT));
    ki.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
    SendInput(1, &ki, sizeof(INPUT));
    SetForegroundWindow(hwnd);
    return GetForegroundWindow() == hwnd;
}

void SleepMs(DWORD ms) { ::Sleep(ms); }

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!len || len >= MAX_PATH) return L".";
    std::wstring full(path, len);
    const auto sep = full.rfind(L'\\');
    return (sep != std::wstring::npos) ? full.substr(0, sep) : full;
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return (a.back() == L'\\' || a.back() == L'/') ? a + b : a + L"\\" + b;
}

std::wstring Escape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t ch : s) {
        switch (ch) {
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n";  break;
        case L'\r': out += L"\\r";  break;
        case L'\t': out += L"\\t";  break;
        case L'|':  out += L"\\p";  break;
        default:    out += ch;      break;
        }
    }
    return out;
}

std::wstring Unescape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i + 1 < s.size()) {
            switch (s[++i]) {
            case L'\\': out += L'\\'; break;
            case L'n':  out += L'\n'; break;
            case L'r':  out += L'\r'; break;
            case L't':  out += L'\t'; break;
            case L'p':  out += L'|';  break;
            default:    out += s[i];  break;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<std::wstring> Split(const std::wstring& s, wchar_t delim) {
    std::vector<std::wstring> parts;
    std::wstring current;
    bool escape = false;
    for (wchar_t ch : s) {
        if (escape) { current += L'\\'; current += ch; escape = false; continue; }
        if (ch == L'\\') { escape = true; continue; }
        if (ch == delim) { parts.push_back(current); current.clear(); }
        else              current += ch;
    }
    if (escape) current += L'\\';
    parts.push_back(current);
    return parts;
}

std::wstring Trim(const std::wstring& s) {
    size_t start = 0;
    while (start < s.size() && iswspace(static_cast<wint_t>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && iswspace(static_cast<wint_t>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

bool CreateDirectoryRecursive(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES)
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;

    std::wstring current;
    current.reserve(path.size());
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == L'\\' || path[i] == L'/') {
            if (!current.empty()) {
                const DWORD a = GetFileAttributesW(current.c_str());
                if (a == INVALID_FILE_ATTRIBUTES) {
                    if (!CreateDirectoryW(current.c_str(), nullptr)) {
                        if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
                    }
                }
            }
            if (i < path.size()) current += path[i];
        } else {
            current += path[i];
        }
    }
    return true;
}

std::string WstrToUtf8(const std::wstring& ws) {
    if (ws.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0,
                                      ws.data(), static_cast<int>(ws.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string result(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0,
                        ws.data(), static_cast<int>(ws.size()),
                        result.data(), n, nullptr, nullptr);
    return result;
}

std::wstring Utf8ToWstr(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0,
                                      s.data(), static_cast<int>(s.size()),
                                      nullptr, 0);
    if (n <= 0) return L"";
    std::wstring result(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0,
                        s.data(), static_cast<int>(s.size()),
                        result.data(), n);
    return result;
}

std::wstring GetTimestampString() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32]{};
    _snwprintf_s(buf, std::size(buf), _TRUNCATE,
                 L"%04d-%02d-%02d %02d:%02d:%02d",
                 st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::wstring DoubleToWstr(double v) {
    wchar_t buf[64]{};
    _snwprintf_s(buf, std::size(buf), _TRUNCATE, L"%.10g", v);
    return buf;
}

#pragma pack(push, 1)
struct BMPFileHeader {
    WORD  bfType      = 0x4D42;
    DWORD bfSize      = 0;
    WORD  bfReserved1 = 0;
    WORD  bfReserved2 = 0;
    DWORD bfOffBits   = 54;
};
struct BMPInfoHeader {
    DWORD biSize          = 40;
    LONG  biWidth         = 0;
    LONG  biHeight        = 0;
    WORD  biPlanes        = 1;
    WORD  biBitCount      = 24;
    DWORD biCompression   = BI_RGB;
    DWORD biSizeImage     = 0;
    LONG  biXPelsPerMeter = 0;
    LONG  biYPelsPerMeter = 0;
    DWORD biClrUsed       = 0;
    DWORD biClrImportant  = 0;
};
#pragma pack(pop)

bool SaveRectAsBmp(const std::wstring& path,
                   const RECT& screenRect,
                   HWND hwndHint) {
    const RECT rc     = NormalizeRect(screenRect);
    const int  width  = rc.right  - rc.left;
    const int  height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return false;

    HDC screen = GetDC(nullptr);
    if (!screen) return false;

    HDC     memdc  = CreateCompatibleDC(screen);
    HBITMAP bmp    = nullptr;
    HGDIOBJ oldBmp = nullptr;
    BOOL    ok     = FALSE;

    auto cleanup = [&]() {
        if (oldBmp) SelectObject(memdc, oldBmp);
        if (bmp)    DeleteObject(bmp);
        if (memdc)  DeleteDC(memdc);
        ReleaseDC(nullptr, screen);
    };

    if (!memdc) { cleanup(); return false; }

    if (hwndHint && IsWindow(hwndHint)) {
        RECT wr{};
        GetWindowRect(hwndHint, &wr);
        const int ww = wr.right - wr.left;
        const int wh = wr.bottom - wr.top;
        if (ww > 0 && wh > 0) {
            HBITMAP wndBmp = CreateCompatibleBitmap(screen, ww, wh);
            if (wndBmp) {
                HGDIOBJ old2 = SelectObject(memdc, wndBmp);
                const BOOL pw = PrintWindow(hwndHint, memdc, PW_RENDERFULLCONTENT)
                             || PrintWindow(hwndHint, memdc, 0);
                if (pw) {
                    const int ox = rc.left - wr.left;
                    const int oy = rc.top  - wr.top;
                    SelectObject(memdc, old2);
                    HDC srcDC = CreateCompatibleDC(screen);
                    HGDIOBJ oldS = SelectObject(srcDC, wndBmp);
                    bmp    = CreateCompatibleBitmap(screen, width, height);
                    oldBmp = SelectObject(memdc, bmp);
                    ok     = BitBlt(memdc, 0, 0, width, height, srcDC, ox, oy, SRCCOPY);
                    SelectObject(srcDC, oldS);
                    DeleteDC(srcDC);
                } else {
                    SelectObject(memdc, old2);
                }
                DeleteObject(wndBmp);
            }
        }
    }

    if (!ok) {
        if (bmp) { DeleteObject(bmp); bmp = nullptr; }
        bmp    = CreateCompatibleBitmap(screen, width, height);
        oldBmp = SelectObject(memdc, bmp);
        ok     = BitBlt(memdc, 0, 0, width, height,
                        screen, rc.left, rc.top, SRCCOPY | CAPTUREBLT);
    }

    if (!ok) { cleanup(); return false; }

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = width;
    bi.bmiHeader.biHeight      = height;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    const int stride = (width * 3 + 3) & ~3;
    std::vector<BYTE> pixels(static_cast<size_t>(stride) * static_cast<size_t>(height));
    if (!GetDIBits(memdc, bmp, 0, static_cast<UINT>(height),
                   pixels.data(), &bi, DIB_RGB_COLORS)) {
        cleanup(); return false;
    }

    BMPFileHeader fh;
    BMPInfoHeader ih;
    ih.biWidth     = width;
    ih.biHeight    = height;
    ih.biSizeImage = static_cast<DWORD>(pixels.size());
    fh.bfSize      = fh.bfOffBits + ih.biSizeImage;

    std::ofstream out(path, std::ios::binary);
    if (!out) { cleanup(); return false; }
    out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char*>(&ih), sizeof(ih));
    out.write(reinterpret_cast<const char*>(pixels.data()),
              static_cast<std::streamsize>(pixels.size()));
    const bool written = out.good();
    cleanup();
    return written;
}
