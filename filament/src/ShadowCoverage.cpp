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

#include "ShadowCoverage.h"

#include <algorithm>
#include <cmath>

namespace filament {

using namespace math;
using namespace utils;

namespace {

constexpr float kEpsilon = 1.0e-6f;

bool isFinite(float value) noexcept {
    return std::isfinite(value);
}

bool isFinite(float3 value) noexcept {
    return isFinite(value.x) && isFinite(value.y) && isFinite(value.z);
}

bool isFinite(float4 value) noexcept {
    return isFinite(value.x) && isFinite(value.y) && isFinite(value.z) && isFinite(value.w);
}

bool isFinite(mat4f const& matrix) noexcept {
    bool finite = true;
    for (size_t i = 0; i < 4; i++) {
        finite = finite && isFinite(matrix[i]);
    }
    return finite;
}

bool isFinite(Aabb const& aabb) noexcept {
    return isFinite(aabb.min) && isFinite(aabb.max);
}

bool isValidAabb(Aabb const& aabb) noexcept {
    return isFinite(aabb) &&
           aabb.min.x <= aabb.max.x &&
           aabb.min.y <= aabb.max.y &&
           aabb.min.z <= aabb.max.z;
}

float clampFinite(float value, float fallback, float low, float high) noexcept {
    if (!isFinite(value)) {
        return fallback;
    }
    return std::clamp(value, low, high);
}

float3 safeNormalize(float3 value, float3 fallback) noexcept {
    if (!isFinite(value)) {
        return fallback;
    }
    float const length2 = dot(value, value);
    if (!isFinite(length2) || length2 < kEpsilon) {
        return fallback;
    }
    return value * (1.0f / std::sqrt(length2));
}

mat4f rigidTransformInverse(mat4f const& matrix) noexcept {
    mat3f const rt = transpose(matrix.upperLeft());
    float3 const t = rt * matrix[3].xyz;
    return mat4f{ rt, -t };
}

mat4f lightViewMatrix(float3 const& direction, float3 const& up) noexcept {
    mat4f const worldFromLight = mat4f{ mat4::lookTo(direction, float3{}, up) };
    return rigidTransformInverse(worldFromLight);
}

mat4f safeProjection(mat4f const& projection, bool valid,
        float nearPlane, float farPlane, float aspect) noexcept {
    if (valid) {
        return projection;
    }
    return mat4f::perspective(45.0f, std::max(aspect, 0.1f), nearPlane, farPlane);
}

Aabb boundsFromCorners(Aabb::Corners const& corners) noexcept {
    Aabb bounds{};
    for (float3 const& corner : corners) {
        bounds.min = min(bounds.min, corner);
        bounds.max = max(bounds.max, corner);
    }
    return bounds;
}

Aabb transformAabb(mat4f const& matrix, Aabb const& aabb) noexcept {
    return Aabb::transform(matrix.upperLeft(), matrix[3].xyz, aabb);
}

Aabb aabbFromLightSpace(Aabb const& lightSpaceBounds, mat4f const& lightView) noexcept {
    Aabb::Corners const corners = lightSpaceBounds.getCorners();
    Aabb::Corners worldCorners{};
    mat4f const inverseLightView = inverse(lightView);
    for (size_t i = 0; i < 8; i++) {
        worldCorners[i] = mat4f::project(inverseLightView, corners[i]);
    }
    return boundsFromCorners(worldCorners);
}

bool computeFrustumCorners(mat4f const& projection, mat4f const& viewInverse,
        float nearPlane, float farPlane, std::array<float3, 8>& corners) noexcept {
    // The clipped/guarded projection may be non-invertible after sanitization. Try the direct
    // inverse first so custom off-axis projections keep their exact coverage.
    mat4f const inverseProjection = inverse(projection);
    bool directInverse = isFinite(inverseProjection);

    if (directInverse) {
        constexpr float3 ndcCorners[8] = {
                { -1.0f, -1.0f, -1.0f },
                {  1.0f, -1.0f, -1.0f },
                { -1.0f,  1.0f, -1.0f },
                {  1.0f,  1.0f, -1.0f },
                { -1.0f, -1.0f,  1.0f },
                {  1.0f, -1.0f,  1.0f },
                { -1.0f,  1.0f,  1.0f },
                {  1.0f,  1.0f,  1.0f },
        };
        for (size_t i = 0; i < 8; i++) {
            float3 const viewPoint = mat4f::project(inverseProjection, ndcCorners[i]);
            corners[i] = mat4f::project(viewInverse, viewPoint);
            if (!isFinite(corners[i]) || !isFinite(viewPoint)) {
                directInverse = false;
                break;
            }
        }
        if (directInverse) {
            return true;
        }
    }

    // Analytic fallback. This also handles infinite-far perspective matrices, for which the
    // NDC z coordinate has no finite world-space inverse.
    float const m00 = projection[0][0];
    float const m11 = projection[1][1];
    bool const orthographic = std::abs(projection[3][3]) > 0.5f;
    if (!isFinite(m00) || !isFinite(m11) || std::abs(m00) < kEpsilon ||
            std::abs(m11) < kEpsilon) {
        return false;
    }

    float const distances[2] = { std::max(nearPlane, kEpsilon), std::max(farPlane, nearPlane) };
    for (size_t d = 0; d < 2; d++) {
        float const distance = distances[d];
        float const x = (orthographic ? 1.0f : distance) / m00;
        float const y = (orthographic ? 1.0f : distance) / m11;
        float const z = -distance;
        size_t index = d * 4;
        corners[index + 0] = mat4f::project(viewInverse, float3{ -x, -y, z });
        corners[index + 1] = mat4f::project(viewInverse, float3{  x, -y, z });
        corners[index + 2] = mat4f::project(viewInverse, float3{ -x,  y, z });
        corners[index + 3] = mat4f::project(viewInverse, float3{  x,  y, z });
    }

    for (float3 const& corner : corners) {
        if (!isFinite(corner)) {
            return false;
        }
    }
    return true;
}

void clampAabbToWorldLimit(Aabb& aabb, float maxWorldCoordinate, bool& clamped) noexcept {
    if (aabb.min.x < -maxWorldCoordinate || aabb.min.y < -maxWorldCoordinate ||
            aabb.min.z < -maxWorldCoordinate || aabb.max.x > maxWorldCoordinate ||
            aabb.max.y > maxWorldCoordinate || aabb.max.z > maxWorldCoordinate) {
        clamped = true;
        aabb.min = max(aabb.min, float3{ -maxWorldCoordinate });
        aabb.max = min(aabb.max, float3{ maxWorldCoordinate });
    }
}

Aabb makeFallbackBounds(float3 const& center, float farPlane,
        float maxFarDistance, float maxWorldCoordinate) noexcept {
    float const halfExtent = std::clamp(farPlane * 0.5f, 1.0f, maxFarDistance * 0.5f);
    Aabb bounds{
        .min = max(center - halfExtent, float3{ -maxWorldCoordinate }),
        .max = min(center + halfExtent, float3{ maxWorldCoordinate }),
    };
    if (bounds.min.x >= bounds.max.x || bounds.min.y >= bounds.max.y ||
            bounds.min.z >= bounds.max.z) {
        bounds.min = center - 1.0f;
        bounds.max = center + 1.0f;
    }
    return bounds;
}

ShadowCoverageResult makeFallbackResult(ShadowCoverageInput const& input,
        ShadowCoverageConfig const& config, ShadowCoverageStatus status,
        float nearPlane, float farPlane, mat4f const& lightView,
        mat4f const& projection) noexcept {
    ShadowCoverageResult result;
    result.valid = true;
    result.status = status | ShadowCoverageStatus::USED_FALLBACK;
    result.lightView = lightView;
    result.coverageProjection = projection;
    result.nearPlane = nearPlane;
    result.farPlane = farPlane;
    result.historySlot = input.historySlot;
    result.frame = input.frame;

    float3 center = input.cameraPosition;
    if (!isFinite(center)) {
        center = float3{};
    }
    result.worldBounds = makeFallbackBounds(center, farPlane,
            config.maxFarDistance, config.maxWorldCoordinate);
    result.lightSpaceBounds = transformAabb(lightView, result.worldBounds);
    result.aspectScale = 1.0f;
    result.texelWorldSize = 0.0f;
    return result;
}

ShadowCoverageResult computeRaw(ShadowCoverageInput const& input,
        ShadowCoverageConfig const& config, ShadowCoverage::Stats& stats) noexcept {
    ShadowCoverageStatus status = ShadowCoverageStatus::OK;

    float const maxFar = std::max(config.maxFarDistance, 1.0f);
    float const maxWorld = std::max(config.maxWorldCoordinate, 1.0f);
    float const referenceAspect = std::clamp(config.referenceAspect, 0.1f, 16.0f);

    bool const viewValid = isFinite(input.view);
    bool const projectionValid = isFinite(input.projection);
    if (!viewValid) {
        status |= ShadowCoverageStatus::INVALID_VIEW;
        stats.invalidMatrixCalls++;
    }
    if (!projectionValid) {
        status |= ShadowCoverageStatus::INVALID_PROJECTION;
        stats.invalidMatrixCalls++;
    }

    constexpr float kMinNearPlane = 1.0e-4f;
    float const safeNear = clampFinite(input.nearPlane, 0.1f, kMinNearPlane, maxFar * 0.5f);
    bool const farPlaneUnsafe = !isFinite(input.farPlane) ||
            input.farPlane <= safeNear || input.farPlane > maxFar;
    float safeFar = isFinite(input.farPlane) ? input.farPlane : maxFar;
    if (farPlaneUnsafe) {
        safeFar = std::clamp(isFinite(input.farPlane) ? input.farPlane : maxFar,
                safeNear + 1.0e-3f, maxFar);
        status |= ShadowCoverageStatus::CLAMPED_FAR;
        stats.clampedFarCalls++;
    }
    if (!(safeFar > safeNear)) {
        safeFar = safeNear + 1.0e-3f;
        status |= ShadowCoverageStatus::CLAMPED_FAR;
        stats.clampedFarCalls++;
    }

    uint32_t const shadowDimension = input.shadowMapDimension;
    bool const zeroShadowMap = shadowDimension < 3u;
    uint32_t const safeShadowDimension = zeroShadowMap ?
            std::max<uint32_t>(config.fallbackShadowMapDimension, 3u) : shadowDimension;
    if (zeroShadowMap) {
        status |= ShadowCoverageStatus::ZERO_SHADOW_MAP;
        stats.zeroShadowMapCalls++;
    }

    float3 lightDirection = safeNormalize(input.lightDirection, float3{ 0.0f, -1.0f, 0.0f });
    if (!isFinite(input.lightDirection) ||
            dot(input.lightDirection, input.lightDirection) < kEpsilon) {
        status |= ShadowCoverageStatus::INVALID_LIGHT_DIRECTION;
    }

    float3 lightUp = safeNormalize(input.lightUp, float3{ 1.0f, 0.0f, 0.0f });
    if (!isFinite(input.lightUp) || dot(input.lightUp, input.lightUp) < kEpsilon) {
        status |= ShadowCoverageStatus::INVALID_LIGHT_UP;
    }
    if (std::abs(dot(lightDirection, lightUp)) > 0.999f) {
        lightUp = std::abs(lightDirection.y) < 0.9f ?
                float3{ 0.0f, 1.0f, 0.0f } : float3{ 1.0f, 0.0f, 0.0f };
        lightUp = safeNormalize(cross(lightDirection, lightUp), float3{ 1.0f, 0.0f, 0.0f });
        status |= ShadowCoverageStatus::INVALID_LIGHT_UP;
    }

    mat4f const lightView = lightViewMatrix(lightDirection, lightUp);
    mat4f const safeView = viewValid ? input.view : mat4f{};
    mat4f const viewInverse = inverse(safeView);

    float aspectScale = 1.0f;
    mat4f coverageProjection = safeProjection(input.projection, projectionValid,
            safeNear, safeFar, referenceAspect);
    if (projectionValid) {
        float const m00 = std::abs(input.projection[0][0]);
        float const m11 = std::abs(input.projection[1][1]);
        if (isFinite(m00) && isFinite(m11) && m00 > kEpsilon && m11 > kEpsilon) {
            float const actualAspect = m11 / m00;
            if (isFinite(actualAspect) && actualAspect > kEpsilon) {
                float const coverageAspect = std::max(actualAspect, referenceAspect);
                aspectScale = std::clamp(coverageAspect / actualAspect, 1.0f, 16.0f);
                if (aspectScale > 1.0f + kEpsilon) {
                    coverageProjection[0][0] /= aspectScale;
                }
            }
        } else {
            status |= ShadowCoverageStatus::INVALID_PROJECTION;
        }
    }

    // The guard is expressed in NDC, not in actual texels: the coverage must not change just
    // because a phone uses a smaller shadow map than a desktop. The reference dimension makes
    // `edgeGuardTexels` meaningful at the common 1024x1024 tier.
    constexpr float kReferenceShadowDimension = 1024.0f;
    float const edgeGuard = std::max(config.edgeGuardNdc,
            float(config.edgeGuardTexels) / kReferenceShadowDimension);
    float const guardScale = 1.0f + std::clamp(edgeGuard, 0.0f, 0.5f);
    coverageProjection[0][0] /= guardScale;
    coverageProjection[1][1] /= guardScale;

    std::array<float3, 8> frustumCorners{};
    bool const cornersValid = (viewValid && projectionValid) &&
            computeFrustumCorners(coverageProjection, viewInverse, safeNear, safeFar,
                    frustumCorners);
    if (!cornersValid) {
        status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
        return makeFallbackResult(input, config, status, safeNear, safeFar,
                lightView, coverageProjection);
    }

    bool receiversValid = isValidAabb(input.receivers);
    bool castersValid = isValidAabb(input.casters);
    if (!receiversValid) {
        status |= ShadowCoverageStatus::EMPTY_RECEIVERS;
        if (isFinite(input.receivers)) {
            status |= ShadowCoverageStatus::INVALID_SCENE_BOUNDS;
        }
    }
    if (!castersValid) {
        status |= ShadowCoverageStatus::EMPTY_CASTERS;
        if (isFinite(input.casters)) {
            status |= ShadowCoverageStatus::INVALID_SCENE_BOUNDS;
        }
    }

    Aabb receivers = input.receivers;
    if (!receiversValid) {
        receivers = boundsFromCorners(Aabb::Corners{ .vertices = {
                frustumCorners[0], frustumCorners[1], frustumCorners[2], frustumCorners[3],
                frustumCorners[4], frustumCorners[5], frustumCorners[6], frustumCorners[7],
        }});
    }
    Aabb casters = castersValid ? input.casters : receivers;

    Aabb const cornerBounds = boundsFromCorners(Aabb::Corners{ .vertices = {
            frustumCorners[0], frustumCorners[1], frustumCorners[2], frustumCorners[3],
            frustumCorners[4], frustumCorners[5], frustumCorners[6], frustumCorners[7],
    }});
    Aabb const lsCorners = transformAabb(lightView, cornerBounds);
    Aabb const lsReceivers = transformAabb(lightView, receivers);
    Aabb const lsCasters = transformAabb(lightView, casters);

    // Keep the intersection of the screen coverage and the scene receivers. Using the full scene
    // bounds here would waste most of the shadow map; using only the camera frustum would clip
    // receivers that straddle the screen edge.
    float const minX = std::max(lsCorners.min.x, lsReceivers.min.x);
    float const minY = std::max(lsCorners.min.y, lsReceivers.min.y);
    float const maxX = std::min(lsCorners.max.x, lsReceivers.max.x);
    float const maxY = std::min(lsCorners.max.y, lsReceivers.max.y);

    Aabb lightSpaceBounds{};
    if (minX >= maxX || minY >= maxY) {
        // A grazing view can make the exact intersection a line or point. Preserve usable
        // coverage instead of dropping all shadows; the guard below expands this to a real area.
        status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
        lightSpaceBounds.min.xy = lsCorners.min.xy;
        lightSpaceBounds.max.xy = lsCorners.max.xy;
    } else {
        lightSpaceBounds.min.xy = { minX, minY };
        lightSpaceBounds.max.xy = { maxX, maxY };
    }

    float const zMin = std::min(lsCasters.min.z, lsReceivers.min.z);
    float const zMax = std::max(lsCasters.max.z, lsReceivers.max.z);
    lightSpaceBounds.min.z = zMin;
    lightSpaceBounds.max.z = zMax;

    if (!isValidAabb(lightSpaceBounds)) {
        status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
        return makeFallbackResult(input, config, status, safeNear, safeFar,
                lightView, coverageProjection);
    }

    float width = lightSpaceBounds.max.x - lightSpaceBounds.min.x;
    float height = lightSpaceBounds.max.y - lightSpaceBounds.min.y;
    float const sceneScale = std::max(1.0f, std::max(width, height));
    float const minExtent = std::max(config.minCoverageWorld,
            sceneScale * std::clamp(config.minCoverageFraction, 0.0f, 0.5f));

    auto const enforceMinimumExtent = [&](float& minValue, float& maxValue, float extent) {
        if (extent < minExtent) {
            float const center = (minValue + maxValue) * 0.5f;
            minValue = center - minExtent * 0.5f;
            maxValue = center + minExtent * 0.5f;
            status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
        }
    };
    enforceMinimumExtent(lightSpaceBounds.min.x, lightSpaceBounds.max.x, width);
    enforceMinimumExtent(lightSpaceBounds.min.y, lightSpaceBounds.max.y, height);

    width = lightSpaceBounds.max.x - lightSpaceBounds.min.x;
    height = lightSpaceBounds.max.y - lightSpaceBounds.min.y;
    float const texelWorldSize = std::max(width, height) /
            float(safeShadowDimension > 2u ? safeShadowDimension - 2u : 1u);
    float const margin = std::max({
            std::max(width, height) * std::clamp(config.minCoverageFraction, 0.0f, 0.5f),
            config.minCoverageWorld,
    });
    lightSpaceBounds.min.xy -= margin;
    lightSpaceBounds.max.xy += margin;

    float const zExtent = lightSpaceBounds.max.z - lightSpaceBounds.min.z;
    float const minDepthExtent = std::max(config.minCoverageWorld,
            std::max(width, height) * std::clamp(config.minCoverageFraction, 0.0f, 0.5f));
    if (zExtent < minDepthExtent) {
        float const center = (lightSpaceBounds.min.z + lightSpaceBounds.max.z) * 0.5f;
        float const extent = minDepthExtent;
        lightSpaceBounds.min.z = center - extent * 0.5f;
        lightSpaceBounds.max.z = center + extent * 0.5f;
        status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
    }

    bool clamped = false;
    clampAabbToWorldLimit(lightSpaceBounds, maxWorld, clamped);
    if (clamped) {
        status |= ShadowCoverageStatus::CLAMPED_COORDINATES;
    }
    if (!isValidAabb(lightSpaceBounds)) {
        status |= ShadowCoverageStatus::DEGENERATE_COVERAGE;
        return makeFallbackResult(input, config, status, safeNear, safeFar,
                lightView, coverageProjection);
    }

    ShadowCoverageResult result;
    result.valid = true;
    result.status = status;
    result.lightView = lightView;
    result.coverageProjection = coverageProjection;
    result.lightSpaceBounds = lightSpaceBounds;
    result.worldBounds = aabbFromLightSpace(lightSpaceBounds, lightView);
    result.nearPlane = std::max(0.01f, -lightSpaceBounds.max.z);
    result.farPlane = std::max(result.nearPlane + 1.0e-3f, -lightSpaceBounds.min.z);
    result.aspectScale = aspectScale;
    result.texelWorldSize = texelWorldSize;
    result.historySlot = input.historySlot;
    result.frame = input.frame;

    if (!isFinite(result.worldBounds) || !isFinite(result.lightSpaceBounds) ||
            !isFinite(result.nearPlane) || !isFinite(result.farPlane)) {
        status |= ShadowCoverageStatus::USED_FALLBACK;
        return makeFallbackResult(input, config, status, safeNear, safeFar,
                lightView, coverageProjection);
    }

    return result;
}

Aabb smoothAabb(Aabb const& previous, Aabb const& current, float shrinkFraction) noexcept {
    float const t = std::clamp(shrinkFraction, 0.0f, 1.0f);
    auto smoothAxis = [t](float const previousValue, float const currentValue,
            bool const isMinimum) {
        if (isMinimum) {
            if (currentValue <= previousValue) {
                return currentValue;
            }
            return previousValue + (currentValue - previousValue) * t;
        }
        if (currentValue >= previousValue) {
            return currentValue;
        }
        return previousValue + (currentValue - previousValue) * t;
    };

    Aabb result;
    result.min.x = smoothAxis(previous.min.x, current.min.x, true);
    result.min.y = smoothAxis(previous.min.y, current.min.y, true);
    result.min.z = smoothAxis(previous.min.z, current.min.z, true);
    result.max.x = smoothAxis(previous.max.x, current.max.x, false);
    result.max.y = smoothAxis(previous.max.y, current.max.y, false);
    result.max.z = smoothAxis(previous.max.z, current.max.z, false);
    return result;
}

} // anonymous namespace

ShadowCoverage::ShadowCoverage() noexcept
        : mConfig() {
}

ShadowCoverage::ShadowCoverage(ShadowCoverageConfig config) noexcept
        : mConfig(config) {
}

void ShadowCoverage::setConfig(ShadowCoverageConfig config) noexcept {
    LockGuard const lock(mMutex);
    mConfig = config;
}

ShadowCoverageConfig ShadowCoverage::getConfig() const noexcept {
    LockGuard const lock(mMutex);
    return mConfig;
}

ShadowCoverageResult ShadowCoverage::computeStateless(ShadowCoverageInput const& input,
        ShadowCoverageConfig const& config) noexcept {
    Stats stats;
    return computeRaw(input, config, stats);
}

ShadowCoverageResult ShadowCoverage::computeLocked(ShadowCoverageInput const& input,
        ShadowCoverageConfig const& config, Stats& stats) noexcept {
    ShadowCoverageResult current = computeRaw(input, config, stats);

    size_t const slot = size_t(input.historySlot) % MAX_HISTORY_SLOTS;
    HistorySlot& history = mHistory[slot];

    bool const shouldRecover = !current.valid ||
            current.has(ShadowCoverageStatus::USED_FALLBACK);
    if (shouldRecover && history.valid) {
        ShadowCoverageResult recovered = history.result;
        recovered.valid = true;
        recovered.status |= ShadowCoverageStatus::RECOVERED_FROM_HISTORY;
        recovered.historySlot = input.historySlot;
        recovered.frame = input.frame;
        current = recovered;
        stats.recoveredCalls++;
    } else if (current.valid && history.valid) {
        Aabb const rawBounds = current.lightSpaceBounds;
        current.lightSpaceBounds = smoothAabb(history.result.lightSpaceBounds,
                rawBounds, config.shrinkFraction);
        if (current.lightSpaceBounds.min.x != rawBounds.min.x ||
                current.lightSpaceBounds.min.y != rawBounds.min.y ||
                current.lightSpaceBounds.min.z != rawBounds.min.z ||
                current.lightSpaceBounds.max.x != rawBounds.max.x ||
                current.lightSpaceBounds.max.y != rawBounds.max.y ||
                current.lightSpaceBounds.max.z != rawBounds.max.z) {
            current.status |= ShadowCoverageStatus::HYSTERESIS_APPLIED;
            current.worldBounds = aabbFromLightSpace(current.lightSpaceBounds,
                    current.lightView);
            current.nearPlane = std::max(0.01f, -current.lightSpaceBounds.max.z);
            current.farPlane = std::max(current.nearPlane + 1.0e-3f,
                    -current.lightSpaceBounds.min.z);
        }
    }

    if (current.valid) {
        history.valid = true;
        history.result = current;
    }

    stats.calls++;
    if (current.degraded()) {
        stats.degradedCalls++;
    }
    stats.historySlotsUsed = 0;
    for (HistorySlot const& slotEntry : mHistory) {
        stats.historySlotsUsed += slotEntry.valid ? 1u : 0u;
    }
    mStats = stats;
    return current;
}

ShadowCoverageResult ShadowCoverage::compute(ShadowCoverageInput const& input) noexcept {
    LockGuard const lock(mMutex);
    Stats stats = mStats;
    return computeLocked(input, mConfig, stats);
}

ShadowCoverageResult ShadowCoverage::getLastResult(uint32_t historySlot) const noexcept {
    LockGuard const lock(mMutex);
    HistorySlot const& history = mHistory[size_t(historySlot) % MAX_HISTORY_SLOTS];
    return history.valid ? history.result : ShadowCoverageResult{};
}

void ShadowCoverage::reset() noexcept {
    LockGuard const lock(mMutex);
    mHistory = {};
    mStats = {};
}

ShadowCoverage::Stats ShadowCoverage::getStats() const noexcept {
    LockGuard const lock(mMutex);
    return mStats;
}

const char* ShadowCoverage::statusName(ShadowCoverageStatus status) noexcept {
    switch (status) {
        case ShadowCoverageStatus::OK:                      return "OK";
        case ShadowCoverageStatus::INVALID_VIEW:            return "INVALID_VIEW";
        case ShadowCoverageStatus::INVALID_PROJECTION:      return "INVALID_PROJECTION";
        case ShadowCoverageStatus::INVALID_LIGHT_DIRECTION: return "INVALID_LIGHT_DIRECTION";
        case ShadowCoverageStatus::INVALID_LIGHT_UP:        return "INVALID_LIGHT_UP";
        case ShadowCoverageStatus::INVALID_SCENE_BOUNDS:    return "INVALID_SCENE_BOUNDS";
        case ShadowCoverageStatus::EMPTY_RECEIVERS:         return "EMPTY_RECEIVERS";
        case ShadowCoverageStatus::EMPTY_CASTERS:           return "EMPTY_CASTERS";
        case ShadowCoverageStatus::ZERO_SHADOW_MAP:         return "ZERO_SHADOW_MAP";
        case ShadowCoverageStatus::CLAMPED_FAR:             return "CLAMPED_FAR";
        case ShadowCoverageStatus::CLAMPED_COORDINATES:     return "CLAMPED_COORDINATES";
        case ShadowCoverageStatus::DEGENERATE_COVERAGE:     return "DEGENERATE_COVERAGE";
        case ShadowCoverageStatus::RECOVERED_FROM_HISTORY:  return "RECOVERED_FROM_HISTORY";
        case ShadowCoverageStatus::HYSTERESIS_APPLIED:      return "HYSTERESIS_APPLIED";
        case ShadowCoverageStatus::USED_FALLBACK:           return "USED_FALLBACK";
    }
    return "MULTIPLE_FLAGS";
}

} // namespace filament
