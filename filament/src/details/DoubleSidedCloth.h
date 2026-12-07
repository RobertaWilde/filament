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

#ifndef TNT_FILAMENT_DETAILS_DOUBLESIDEDCLOTH_H
#define TNT_FILAMENT_DETAILS_DOUBLESIDEDCLOTH_H

#include <filament/MaterialEnums.h>

#include <math/vec3.h>
#include <math/vec4.h>

#include <cstdint>

namespace filament {

/**
 * CPU-side mirror of the double-sided cloth decision table implemented in
 * shaders/src/surface_double_sided_cloth.fs. The table maps the four-tuple
 * (material shading model, double-sided flag, face orientation, thickness) to
 * the normal direction used for shading and the thickness-attenuated
 * transmission coefficient. It is evaluated before shading takes place.
 *
 * Boundary conditions:
 *   1. thickness == 0               -> transmission 1 (sheer fabric)
 *   2. degenerate normal            -> rebuilt, never fed to shading as zero
 *   3. single-sided forced double   -> rejected by validateDoubleSidedRequest
 *   4. transmission > 1            -> clamped to the physical [0, 1] range
 */
class DoubleSidedCloth {
public:
    // Face orientation of the fragment being shaded, as reported by the
    // rasterizer (equivalent to gl_FrontFacing in the shader).
    enum class FaceOrientation : uint8_t {
        FRONT,
        BACK,
    };

    struct TableEntry {
        Shading shadingModel          = Shading::LIT;
        bool doubleSidedCapability    = false;
        bool doubleSidedEnabled       = false;
        FaceOrientation face          = FaceOrientation::FRONT;
        // true when the shading normal must be flipped for this fragment.
        bool flipNormal               = false;
        // Normalized transmission coefficient in [0, 1].
        float transmission            = 0.0f;
        // Sanitized thickness, always finite and non-negative.
        float thickness               = 0.0f;
    };

    // Normal length below which an interpolated normal is considered
    // degenerate. Kept in sync with DOUBLE_SIDED_CLOTH_NORMAL_EPS on the GPU.
    static constexpr float NORMAL_EPSILON = 1e-6f;

    // Transmission is an exponential attenuation of the thickness, matching
    // computeClothTransmission() in surface_double_sided_cloth.fs.
    static float computeTransmission(float thickness) noexcept;

    // Sanitizes a potentially degenerate world-space normal. A zero-length
    // normal is rebuilt perpendicular to the view vector so shading stays
    // finite. The returned vector is always unit length.
    static math::float3 sanitizeNormal(
            math::float3 normal, math::float3 view) noexcept;

    // Evaluates the material / double-sided / face / transmission table for a
    // single fragment configuration. The geometric normal is expressed in
    // world space and points toward the viewer after any framework flip; the
    // returned shading normal follows the same convention and is never
    // degenerate.
    static TableEntry evaluate(Shading shadingModel,
            bool doubleSidedCapability, bool doubleSidedEnabled,
            FaceOrientation face, float thickness,
            math::float3 geometricNormal, math::float3 view,
            math::float3& outShadingNormal) noexcept;

    // Boundary 3: a material without the double-sided capability cannot be
    // forced double-sided at runtime. Returns false when the request is
    // invalid, mirroring FMaterialInstance::setDoubleSided().
    static bool validateDoubleSidedRequest(
            bool doubleSidedCapability, bool requested) noexcept;

    // Back-face consistency check. A back face is consistent when its
    // sanitized shading and geometric normals both point toward the viewer,
    // stay unit length, and the transmission coefficient lies in [0, 1].
    // Returns true when the entry satisfies every invariant.
    struct ConsistencyReport {
        bool normalUnitLength       = false;
        bool geometricUnitLength    = false;
        bool facesViewer            = false;
        bool transmissionInRange    = false;
        bool consistent             = false;
    };
    static ConsistencyReport validateBackFace(TableEntry const& entry,
            math::float3 shadingNormal, math::float3 geometricNormal,
            math::float3 view) noexcept;
};

} // namespace filament

#endif // TNT_FILAMENT_DETAILS_DOUBLESIDEDCLOTH_H
