#pragma once
#include "Model.h"
#include "UiaContext.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

class RecorderEngine {
public:
    explicit RecorderEngine(UiaContext& uia);
    ~RecorderEngine();

    bool Start();
    void Stop();

    bool IsRecording()       const { return recording_; }
    bool IsProcessingClick() const { return activeClicks_.load() > 0; }
    const std::vector<Step>& Steps() const { return steps_; }

private:
    static RecorderEngine* instance_;
    static HHOOK            mouseHook_;
    static LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam);

    // ---------- hook-thread state (written only by hook, read only by hook) --
    UiaContext& uia_;
    bool        recording_    = false;
    ULONGLONG   startTick_    = 0;
    POINT       lastHoverPt_  {};
    bool        hasHoverPt_   = false;
    ULONGLONG   lastHoverTick_= 0;

    // ---------- inter-thread event -----------------------------------------
    struct PendingClick {
        POINT    clickPt;
        POINT    hoverPt;
        bool     hasHoverPt = false;
        HWND     hwndAtClick = nullptr;  // captured via Win32 (safe on hook thread)
        RECT     windowRectAtClick{};    // window rect at click time
        DWORD    pidAtClick = 0;
    };

    std::thread              workerThread_;
    std::mutex               queueMtx_;
    std::condition_variable  queueCv_;
    std::queue<PendingClick> clickQueue_;
    std::atomic<bool>        workerRunning_{ false };
    std::atomic<int>         activeClicks_ { 0 };

    std::vector<Step> steps_;
    int               imageCounter_ = 0;

    void OnMouseMove(POINT pt);
    void OnLeftClick(POINT pt);
    void WorkerLoop();
    void ProcessClick(UiaContext& workerUia, const PendingClick& ev);
    void SaveImagesForStep(Step& step, POINT clickPoint,
                           HWND owningWnd, const RECT& fallbackRect);
    std::wstring BuildStepImageName(const std::wstring& prefix, int idx) const;
};
