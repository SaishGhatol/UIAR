#include "OpenCvMatcher.h"
#include "WinHelpers.h"

#ifdef USE_OPENCV_FALLBACK
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/core/utils/logger.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

    // ---------------------------------------------------------------------------
    // CaptureWindowToBgr
    // Captures the full window (including content rendered off-screen by DWM)
    // into a BGR cv::Mat.  Tries PrintWindow (PW_RENDERFULLCONTENT) first for
    // GPU-composited windows (Electron / UWP / DWM), falls back to BitBlt.
    // ---------------------------------------------------------------------------
    bool CaptureWindowToBgr(HWND hwnd, cv::Mat& out) {
        if (!IsWindow(hwnd)) return false;

        RECT wr{};
        if (!GetWindowRect(hwnd, &wr)) return false;

        const int width = wr.right - wr.left;
        const int height = wr.bottom - wr.top;
        if (width <= 0 || height <= 0) return false;

        HDC    screenDC = GetDC(nullptr);
        if (!screenDC) return false;

        HDC     memDC = CreateCompatibleDC(screenDC);
        HBITMAP bmp = CreateCompatibleBitmap(screenDC, width, height);
        HGDIOBJ oldBmp = nullptr;
        BOOL    ok = FALSE;

        if (!memDC || !bmp) {
            if (memDC) DeleteDC(memDC);
            if (bmp)   DeleteObject(bmp);
            ReleaseDC(nullptr, screenDC);
            return false;
        }
        oldBmp = SelectObject(memDC, bmp);

        // PW_RENDERFULLCONTENT captures GPU-composited content (DWM, Electron, UWP).
        if (PrintWindow(hwnd, memDC, PW_RENDERFULLCONTENT)) ok = TRUE;
        else if (PrintWindow(hwnd, memDC, 0))               ok = TRUE;
        else {
            ok = BitBlt(memDC, 0, 0, width, height,
                screenDC, wr.left, wr.top, SRCCOPY | CAPTUREBLT);
        }

        if (ok) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = width;
            bi.bmiHeader.biHeight = -height; // top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 24;
            bi.bmiHeader.biCompression = BI_RGB;

            cv::Mat img(height, width, CV_8UC3);
            if (GetDIBits(memDC, bmp, 0, static_cast<UINT>(height),
                img.data, &bi, DIB_RGB_COLORS))
                out = img;
            else
                ok = FALSE;
        }

        SelectObject(memDC, oldBmp);
        DeleteObject(bmp);
        DeleteDC(memDC);
        ReleaseDC(nullptr, screenDC);
        return ok && !out.empty();
    }

    // ---------------------------------------------------------------------------
    // LoadTemplateImage
    // Loads any image format OpenCV supports via binary file read (handles Unicode
    // paths on Windows, which cv::imread does not reliably support).
    // ---------------------------------------------------------------------------
    cv::Mat LoadTemplateImage(const std::wstring& path) {
        if (path.empty()) return {};
        FILE* fp = nullptr;
        _wfopen_s(&fp, path.c_str(), L"rb");
        if (!fp) return {};

        fseek(fp, 0, SEEK_END);
        const long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz <= 0) { fclose(fp); return {}; }

        std::vector<uchar> buf(static_cast<size_t>(sz));
        const bool readOk = (fread(buf.data(), 1, buf.size(), fp) == buf.size());
        fclose(fp);
        if (!readOk) return {};

        return cv::imdecode(buf, cv::IMREAD_COLOR);
    }

    // ---------------------------------------------------------------------------
    // PreprocessForMatching
    // Converts BGR to grayscale then applies CLAHE (Contrast Limited Adaptive
    // Histogram Equalisation).  This makes matching robust against:
    //   – Windows theme changes (light ↔ dark mode)
    //   – DPI-scaling colour shifts
    //   – Minor lighting differences between record and replay sessions
    // ---------------------------------------------------------------------------
    cv::Mat PreprocessForMatching(const cv::Mat& bgr) {
        if (bgr.empty()) return {};

        cv::Mat gray;
        if (bgr.channels() == 1)
            gray = bgr.clone();
        else
            cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);

        auto clahe = cv::createCLAHE(2.0, cv::Size(8, 8));
        cv::Mat eq;
        clahe->apply(gray, eq);
        return eq;
    }

    cv::Mat PreprocessEdges(const cv::Mat& grayOrBgr) {
        const cv::Mat gray = PreprocessForMatching(grayOrBgr);
        if (gray.empty()) return {};
        cv::Mat edges;
        cv::Canny(gray, edges, 60.0, 160.0, 3, true);
        return edges;
    }

    // ---------------------------------------------------------------------------
    // MatchInRegion
    // Runs TM_CCOEFF_NORMED on a single (src, templ) pair.
    // Returns true if the best score meets threshold.
    // ---------------------------------------------------------------------------
    bool MatchSingle(const cv::Mat& src, const cv::Mat& templ,
        cv::Point& outLoc, double& outScore) {
        if (src.empty() || templ.empty()) return false;
        if (templ.cols > src.cols || templ.rows > src.rows) return false;
        if (templ.cols < 6 || templ.rows < 6) return false;

        cv::Mat result;
        cv::matchTemplate(src, templ, result, cv::TM_CCOEFF_NORMED);

        double    minVal, maxVal;
        cv::Point minLoc, maxLoc;
        cv::minMaxLoc(result, &minVal, &maxVal, &minLoc, &maxLoc);

        outLoc = maxLoc;
        outScore = maxVal;
        return true;
    }

    bool MatchInRegion(const cv::Mat& srcGray, const cv::Mat& templGray,
        const cv::Mat& srcEdges, const cv::Mat& templEdges,
        double threshold,
        cv::Point& outLoc, double& outScore) {
        cv::Point locGray{};
        double scoreGray = -1.0;
        const bool okGray = MatchSingle(srcGray, templGray, locGray, scoreGray);

        cv::Point locEdge{};
        double scoreEdge = -1.0;
        const bool okEdge = MatchSingle(srcEdges, templEdges, locEdge, scoreEdge);

        if (!okGray && !okEdge) return false;

        // Prefer the stronger signal. Edge matching helps when theme or colors change.
        if (scoreEdge > scoreGray + 0.015) {
            outLoc = locEdge;
            outScore = scoreEdge;
        } else {
            outLoc = locGray;
            outScore = scoreGray;
        }
        return outScore >= threshold;
    }

    // ---------------------------------------------------------------------------
    // BuildScaleList
    // Returns scales ordered centre-out so scale=1.0 is tried first (fast exit
    // when DPI matches), then expanding to cover DPI ratios from 60% to 160%.
    // Common DPI fractions are inserted explicitly for accuracy.
    // ---------------------------------------------------------------------------
    std::vector<double> BuildScaleList() {
        std::vector<double> scales;

        // Systematic sweep: 0.60 → 1.60 in 0.05 steps, ordered centre-out.
        scales.push_back(1.00);
        for (double d = 0.05; d <= 0.45; d += 0.05) {
            scales.push_back(1.00 - d);
            scales.push_back(1.00 + d);
        }
        // Extend to cover 100→150% and 150→100% DPI ratios.
        for (double s : { 1.50, 1.55, 1.60, 0.55, 0.60 }) {
            scales.push_back(s);
        }
        // Exact common DPI fractions not covered above.
        for (double s : { 1.25, 0.80, 1.333, 0.75, 0.667, 1.50 }) {
            // avoid duplicates
            bool dup = false;
            for (double e : scales) if (std::abs(e - s) < 0.01) { dup = true; break; }
            if (!dup) scales.push_back(s);
        }
        return scales;
    }

} // namespace

#endif // USE_OPENCV_FALLBACK

// ---------------------------------------------------------------------------
// FindOnWindow
// ---------------------------------------------------------------------------
bool OpenCvMatcher::FindOnWindow(HWND hwnd,
    const std::wstring& templatePath,
    POINT& outTopLeft,
    double& outScore,
    double threshold,
    const RECT* hintScreenRect) const {
#ifdef USE_OPENCV_FALLBACK
    // Suppress the noisy "plugin loader: DLL not found" messages that OpenCV
    // emits on first use when optional parallel backends (TBB, OpenMP) are
    // absent.  ERROR level keeps real errors visible.
    static bool logLevelSet = false;
    if (!logLevelSet) {
        cv::utils::logging::setLogLevel(cv::utils::logging::LOG_LEVEL_ERROR);
        logLevelSet = true;
    }

    outScore = 0.0;
    if (!IsWindow(hwnd) || templatePath.empty()) return false;

    // ── 1. Capture live window ──────────────────────────────────────────
    cv::Mat windowBgr;
    if (!CaptureWindowToBgr(hwnd, windowBgr) || windowBgr.empty()) return false;

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;

    // ── 2. Load template ────────────────────────────────────────────────
    const cv::Mat templBgr = LoadTemplateImage(templatePath);
    if (templBgr.empty()) return false;

    // ── 3. Preprocess: grayscale + CLAHE ────────────────────────────────
    // This is the most impactful accuracy improvement: matching in grayscale
    // with normalised contrast eliminates sensitivity to theme/colour changes.
    const cv::Mat windowGray  = PreprocessForMatching(windowBgr);
    const cv::Mat templGray   = PreprocessForMatching(templBgr);
    const cv::Mat windowEdges = PreprocessEdges(windowGray);
    const cv::Mat templEdges  = PreprocessEdges(templGray);

    // ── 4. Build ROI search region (if hint provided) ───────────────────
    // Search within a padded region around the expected element location
    // before falling back to a full-window scan.  This is both faster and
    // avoids false positives from visually similar elements elsewhere.
    struct Region { cv::Mat gray; cv::Mat edges; cv::Point offset; };
    std::vector<Region> regions;

    if (hintScreenRect) {
        const int pad = 80; // generous padding: handles element relayout
        const int rx = std::max(0, (int)(hintScreenRect->left - wr.left) - pad);
        const int ry = std::max(0, (int)(hintScreenRect->top - wr.top) - pad);
        const int rr = std::min(windowGray.cols,
            (int)(hintScreenRect->right - wr.left) + pad);
        const int rb = std::min(windowGray.rows,
            (int)(hintScreenRect->bottom - wr.top) + pad);
        const int rw = rr - rx;
        const int rh = rb - ry;
        if (rw >= templGray.cols && rh >= templGray.rows)
            regions.push_back({ windowGray(cv::Rect(rx, ry, rw, rh)), windowEdges(cv::Rect(rx, ry, rw, rh)), {rx, ry} });
    }
    // Always add full-window as the final fallback region.
    regions.push_back({ windowGray, windowEdges, {0, 0} });

    // ── 5. Multi-scale matching ─────────────────────────────────────────
    const std::vector<double> scales = BuildScaleList();

    double    bestScore = -1.0;
    cv::Point bestLoc{};
    cv::Point bestOffset{};
    bool      matched = false;

    for (const auto& region : regions) {
        for (double scale : scales) {
            cv::Mat templGrayScaled;
            cv::Mat templEdgeScaled;
            if (std::abs(scale - 1.0) < 1e-9) {
                templGrayScaled = templGray;
                templEdgeScaled = templEdges;
            }
            else {
                const int sw = static_cast<int>(templGray.cols * scale);
                const int sh = static_cast<int>(templGray.rows * scale);
                if (sw < 6 || sh < 6) continue;
                const auto interp = (scale < 1.0) ? cv::INTER_AREA : cv::INTER_CUBIC;
                cv::resize(templGray, templGrayScaled, cv::Size(sw, sh), 0, 0, interp);
                cv::resize(templEdges, templEdgeScaled, cv::Size(sw, sh), 0, 0, interp);
            }

            if (templGrayScaled.cols > region.gray.cols || templGrayScaled.rows > region.gray.rows)
                continue;

            cv::Point loc{};
            double    score = -1.0;
            const bool hit = MatchInRegion(region.gray, templGrayScaled,
                region.edges, templEdgeScaled, threshold, loc, score);

            if (score > bestScore) {
                bestScore = score;
                bestLoc = loc;
                bestOffset = region.offset;
                if (hit) matched = true;
            }
        }

        // Early exit: strong ROI match found — no need to search full window.
        if (matched && bestScore >= threshold + 0.08) break;
    }

    if (!matched) {
        const double relaxedThreshold = hintScreenRect ? std::max(0.70, threshold - 0.05) : threshold;
        if (bestScore < relaxedThreshold) return false;
        matched = true;
    }

    // ── 6. Convert match position to absolute screen coordinates ────────
    // bestLoc is relative to the region's top-left; bestOffset places the
    // region within the window; wr.left/top places the window on screen.
    outTopLeft.x = wr.left + bestOffset.x + bestLoc.x;
    outTopLeft.y = wr.top + bestOffset.y + bestLoc.y;
    outScore = bestScore;
    return true;

#else
    (void)hwnd; (void)templatePath; (void)outTopLeft;
    (void)outScore; (void)threshold; (void)hintScreenRect;
    return false;
#endif
}