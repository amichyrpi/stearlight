#pragma once

#include <algorithm>
#include <cmath>
#include <openxr/openxr.h>

namespace quest {
constexpr int focusDegrees = 43;
constexpr int focusPixels = 1152;
constexpr float radiansPerDegree = 0.017453292519943295f;
constexpr float focusHalfAngle = focusDegrees * radiansPerDegree / 2;

struct FocusView {
    XrFovf fov{-focusHalfAngle, focusHalfAngle, focusHalfAngle, -focusHalfAngle};
    float crop[4]{}; // Bounded rectangle in the Linux eye texture, with top-left origin.

    bool fit(const XrFovf& full) {
        if (!(full.angleLeft <= fov.angleLeft && full.angleRight >= fov.angleRight &&
              full.angleDown <= fov.angleDown && full.angleUp >= fov.angleUp))
            return false;
        const float left = std::tan(full.angleLeft), right = std::tan(full.angleRight);
        const float bottom = std::tan(full.angleDown), top = std::tan(full.angleUp);
        const float inset = std::tan(focusHalfAngle);
        if (!(left < -inset && right > inset && bottom < -inset && top > inset) ||
            !std::isfinite(left) || !std::isfinite(right) ||
            !std::isfinite(bottom) || !std::isfinite(top))
            return false;
        crop[0] = (-inset - left) / (right - left);
        crop[1] = (top - inset) / (top - bottom);
        crop[2] = (inset - left) / (right - left);
        crop[3] = (top + inset) / (top - bottom);
        return true;
    }

    int pixelsPerDegree(unsigned width, unsigned height) const {
        const float span = std::min({float(focusPixels), width * (crop[2] - crop[0]),
                                    height * (crop[3] - crop[1])});
        return std::lround(span * radiansPerDegree / (2 * std::tan(focusHalfAngle)));
    }
};
}
