#pragma once
#include <string>
#include <windows.h>

class OpenCvMatcher {
public:
    // Searches the target window for templatePath using multi-scale grayscale
    // template matching with CLAHE contrast normalisation.
    //
    // outTopLeft  — absolute screen coords of the match's top-left corner.
    // outScore    — normalised match quality [0..1].
    // threshold   — minimum score to accept a match (default 0.75).
    // hintScreenRect — optional screen-space rect near where the element is
    //                  expected; enables a fast ROI search before the full
    //                  window scan.  Pass nullptr to skip.
    //
    // Returns false when USE_OPENCV_FALLBACK is not defined or no match found.
    bool FindOnWindow(HWND hwnd,
                      const std::wstring& templatePath,
                      POINT& outTopLeft,
                      double& outScore,
                      double threshold = 0.75,
                      const RECT* hintScreenRect = nullptr) const;
};

