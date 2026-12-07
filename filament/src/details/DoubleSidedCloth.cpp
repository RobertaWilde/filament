/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include "details/DoubleSidedCloth.h"

#include <algorithm>
#include <cmath>

namespace filament {

using math::float3;

float DoubleSidedCloth::computeTransmission(float thickness) noexcept {
    // Boundary 1: thickness == 0 transmits fully; negative thickness is
    // invalid and treated as zero rather than producing transmission > 1.
    float const safeThickness = std::max(thickness, 0.0f);
    float const transmission = std::exp(-safeThickness);
    // Boundary 4: clamp so a custom (or corrupt) input can never escape [0, 1].
    return std::clamp(transmission, 0.0f, 1.0f);
}

float3 DoubleSidedCloth::sanitizeNormal(float3 normal, float3 view) noexcept {
    // Boundary 2: rebuild a perpendicular normal from the view vector instead
    // of normalizing a zero-length vector (which would yield NaNs).
    if (dot(normal, normal) <= NORMAL_EPSILON) {
        float3 const axis = std::fabs(view.x) < 0.99f ?
                float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
        return normalize(cross(axis, view));
    }
    return normalize(normal);
}

DoubleSidedCloth::TableEntry DoubleSidedCloth::evaluate(
        Shading const shadingModel,
        bool const doubleSidedCapability, bool const doubleSidedEnabled,
        FaceOrientation const face, float const thickness,
        float3 geometricNormal, float3 const view,
        float3& outShadingNormal) noexcept {
    TableEntry entry;
    entry.shadingModel = shadingModel;
    entry.doubleSidedCapability = doubleSidedCapability;
    entry.face = face;
    entry.thickness = std::max(thickness, 0.0f);

    // Boundary 3: only honor the runtime flag when the material was compiled
    // with the double-sided capability.
    bool const effectiveDoubleSided =
            validateDoubleSidedRequest(doubleSidedCapability, doubleSidedEnabled);
    entry.doubleSidedEnabled = effectiveDoubleSided;

    bool const isBackFace =
            effectiveDoubleSided && face == FaceOrientation::BACK;
    entry.flipNormal = isBackFace;

    geometricNormal = sanitizeNormal(geometricNormal, view);
    if (isBackFace) {
        // The shader framework flips the tangent frame for back faces; the
        // table records the flip explicitly so callers can audit it.
        geometricNormal = -geometricNormal;
    }

    outShadingNormal = geometricNormal;

    if (effectiveDoubleSided && shadingModel == Shading::CLOTH) {
        entry.transmission = computeTransmission(entry.thickness);
    } else {
        // Single-sided or non-cloth materials never transmit through fabric.
        entry.transmission = 0.0f;
    }
    return entry;
}

bool DoubleSidedCloth::validateDoubleSidedRequest(
        bool const doubleSidedCapability, bool const requested) noexcept {
    // Enabling double-sided mode requires the capability; disabling is always
    // valid regardless of capability.
    return !requested || doubleSidedCapability;
}

DoubleSidedCloth::ConsistencyReport DoubleSidedCloth::validateBackFace(
        TableEntry const& entry,
        float3 const shadingNormal, float3 const geometricNormal,
        float3 const view) noexcept {
    ConsistencyReport report;
    report.normalUnitLength =
            std::fabs(length(shadingNormal) - 1.0f) <= NORMAL_EPSILON;
    report.geometricUnitLength =
            std::fabs(length(geometricNormal) - 1.0f) <= NORMAL_EPSILON;
    // Back faces must shade toward the viewer, otherwise the fabric renders
    // black. A small negative tolerance absorbs interpolation error.
    bool const facingViewer = entry.face != FaceOrientation::BACK ||
            (dot(shadingNormal, view) >= -NORMAL_EPSILON &&
             dot(geometricNormal, view) >= -NORMAL_EPSILON);
    report.facesViewer = facingViewer;
    report.transmissionInRange =
            entry.transmission >= 0.0f && entry.transmission <= 1.0f;
    report.consistent = report.normalUnitLength &&
            report.geometricUnitLength && report.facesViewer &&
            report.transmissionInRange;
    return report;
}

} // namespace filament
