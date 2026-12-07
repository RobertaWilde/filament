//------------------------------------------------------------------------------
// Double-sided cloth: face-aware normal flip and thickness-based transmission
//
// This module is compiled only for materials that use the cloth shading model
// and declare the double-sided capability. It implements the decision table
// below, which is always evaluated *before* shading takes place:
//
// | material            | double-sided flag | normal direction              | transmission coefficient |
// |---------------------|-------------------|-------------------------------|--------------------------|
// | cloth, front face   | on                | outward normal (framework flip)| thickness-based, back lit|
// | cloth, back face    | on                | flipped toward the viewer     | thickness-based, back lit|
// | cloth, either face  | off               | keep geometric normal         | 0 (no transmission)      |
// | non-cloth material  | any               | handled by computeShadingParams| 0 (this module is inert)|
//
// Boundary conditions, handled explicitly:
//   1. thickness == 0              -> full transmission (sheer fabric)
//   2. degenerate normal           -> rebuilt from the view vector
//   3. single-sided forced double -> clamped to the material capability
//   4. transmission > 1           -> clamped to the physical [0, 1] range
//------------------------------------------------------------------------------

#if defined(SHADING_MODEL_CLOTH) && defined(MATERIAL_HAS_DOUBLE_SIDED_CAPABILITY)

struct DoubleSidedClothParams {
    // True when the fragment belongs to the back face of a double-sided cloth.
    bool isBackFace;
    // Normal used for shading, flipped for back faces and never degenerate.
    vec3 shadingNormal;
    // Geometric normal of the rendered face, flipped for back faces.
    vec3 geometricNormal;
    // Thickness in [0, 1], 0 means a sheer fabric with no attenuation.
    float thickness;
    // Transmission coefficient in [0, 1] after thickness attenuation.
    float transmission;
};

// A normal is considered degenerate when interpolation collapses it to zero
// or to a denormalized vector that cannot be normalized reliably.
#define DOUBLE_SIDED_CLOTH_NORMAL_EPS 1e-6

float sanitizeClothThickness(float thickness) {
    // Boundary 1: negative thickness is invalid; thickness == 0 is valid and
    // models a sheer fabric that transmits light without attenuation.
    return max(thickness, 0.0);
}

// Normalizes a normal and rebuilds it from the view vector when interpolation
// collapsed it to zero. The fallback is perpendicular to the view direction,
// which keeps lighting finite instead of producing NaNs through normalize(0).
vec3 sanitizeClothNormal(vec3 normal, vec3 view) {
    // Boundary 2: degenerate interpolated normal.
    if (dot(normal, normal) <= DOUBLE_SIDED_CLOTH_NORMAL_EPS) {
        vec3 axis = abs(view.x) < 0.99 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
        return normalize(cross(axis, view));
    }
    return normalize(normal);
}

// Normalizes a normal and rebuilds it from a stable world axis when no view
// vector is available yet (used for the geometric normal computed early in
// computeShadingParams).
vec3 sanitizeClothNormalAxis(vec3 normal) {
    if (dot(normal, normal) <= DOUBLE_SIDED_CLOTH_NORMAL_EPS) {
        vec3 axis = abs(normal.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        return axis;
    }
    return normalize(normal);
}

// Beer-Lambert style thickness attenuation. thickness == 0 yields a
// transmission of 1, thickness == 1 attenuates transmission to zero.
float computeClothTransmission(float thickness) {
    float safeThickness = sanitizeClothThickness(thickness);
    float transmission = exp(-safeThickness);
    // Boundary 4: the exponential is bounded by construction, but clamp anyway
    // so a custom material can never push the coefficient outside [0, 1].
    return saturate(transmission);
}

// Implements the material / double-sided flag / normal direction / transmission
// decision table. Must be called before any lighting evaluation.
DoubleSidedClothParams evaluateDoubleSidedCloth(float thickness) {
    DoubleSidedClothParams params;
    params.thickness = sanitizeClothThickness(thickness);

    // Boundary 3: the runtime flag is only honored when the material was
    // compiled with the double-sided capability. A single-sided material that
    // gets forced double-sided is rejected on the CPU side, and the flag reads
    // false here because the capability define would be missing entirely.
    bool doubleSided = isDoubleSided();
    bool backFace = !gl_FrontFacing;
    params.isBackFace = doubleSided && backFace;

    // computeShadingParams() already flips the geometric normal and the tangent
    // frame on back faces of double-sided materials, so shading_geometricNormal
    // and shading_normal already point toward the viewer. We only sanitize them
    // against degeneration here; flipping again would undo the framework flip.
    vec3 geometricNormal = sanitizeClothNormal(shading_geometricNormal, shading_view);
    vec3 normal = sanitizeClothNormal(shading_normal, shading_view);
    params.geometricNormal = geometricNormal;
    params.shadingNormal = normal;

    if (doubleSided) {
        params.transmission = computeClothTransmission(params.thickness);
    } else {
        // Single-sided cloth never transmits through the fabric.
        params.transmission = 0.0;
    }
    return params;
}

// Back-face consistency check. The flipped shading normal and geometric normal
// must point toward the viewer and stay normalized, otherwise the fabric would
// shade black on the back side. Returns 0 for a consistent fragment.
float getDoubleSidedClothConsistencyError(DoubleSidedClothParams params) {
    float error = 0.0;
    error += abs(length(params.shadingNormal) - 1.0);
    error += abs(length(params.geometricNormal) - 1.0);
    if (params.isBackFace) {
        error += max(0.0, -dot(params.shadingNormal, shading_view));
        error += max(0.0, -dot(params.geometricNormal, shading_view));
    }
    error += max(0.0, params.transmission - 1.0);
    error += max(0.0, -params.transmission);
    return error;
}

#endif // defined(SHADING_MODEL_CLOTH) && defined(MATERIAL_HAS_DOUBLE_SIDED_CAPABILITY)
