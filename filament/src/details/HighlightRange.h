/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef TNT_FILAMENT_DETAILS_HIGHLIGHTRANGE_H
#define TNT_FILAMENT_DETAILS_HIGHLIGHTRANGE_H

#include <math/vec3.h>

#include <algorithm>

namespace filament {
namespace details {

// Highest linear luminance representable by the color grading LUT, i.e.
// LogC_to_linear(1.0). This must stay in sync with HDR_MAX_LUMINANCE in
// shaders/src/common_math.glsl.
constexpr float kMaxHdrLuminance = 58.8566f;

/**
 * Soft ceiling for pre-exposed HDR radiance.
 *
 * f(x) = x                                      if x <= K/2
 * f(x) = K - (K/2)^2 / x                        if x >  K/2
 *
 * The function is monotonic, C1 continuous, and identity below K/2. It
 * approaches K for very bright, overlapping highlights instead of clipping
 * them to a single constant white.
 */
inline float softClipHdr(float x) noexcept {
    constexpr float knee = 0.5f * kMaxHdrLuminance;
    if (x <= knee) {
        return x;
    }
    return kMaxHdrLuminance - (knee * knee) / x;
}

inline math::float3 softClipHdr(math::float3 const& color) noexcept {
    constexpr float knee = 0.5f * kMaxHdrLuminance;
    float const peak = std::max(color.x, std::max(color.y, color.z));
    if (peak <= knee) {
        return color;
    }
    float const compressedPeak = kMaxHdrLuminance - (knee * knee) / peak;
    return color * (compressedPeak / peak);
}

} // namespace details
} // namespace filament

#endif // TNT_FILAMENT_DETAILS_HIGHLIGHTRANGE_H
