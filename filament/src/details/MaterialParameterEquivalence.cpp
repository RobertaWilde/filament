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

#include "details/MaterialParameterEquivalence.h"

#include <algorithm>
#include <cmath>

namespace filament {

uint8_t MaterialParameterEquivalence::quantizeUnit8(float const value) noexcept {
    float const canonical = canonicalizeUnitScalar(value);
    float const scaled = canonical * 255.0f;
    int const code = static_cast<int>(std::round(scaled));
    return static_cast<uint8_t>(std::clamp(code, 0, 255));
}

float MaterialParameterEquivalence::decodeUnit8(
        uint8_t const code, TransferFunction const transfer) noexcept {
    float const normalized = static_cast<float>(code) / 255.0f;
    return transfer == TransferFunction::SRGB ? srgbToLinear(normalized) : normalized;
}

float MaterialParameterEquivalence::srgbToLinear(float const encoded) noexcept {
    float const value = std::clamp(encoded, 0.0f, 1.0f);
    if (value <= 0.04045f) {
        return value / 12.92f;
    }
    return std::pow((value + 0.055f) / 1.055f, 2.4f);
}

float MaterialParameterEquivalence::linearToSrgb(float const linear) noexcept {
    float const value = std::clamp(linear, 0.0f, 1.0f);
    if (value <= 0.0031308f) {
        return value * 12.92f;
    }
    return 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

MaterialParameterEquivalence::TextureSample
MaterialParameterEquivalence::sampleTextureScalar8(PairInput const& input) noexcept {
    TextureSample result;

    auto const channelIndex = static_cast<uint32_t>(input.channel);
    if (input.pixels == nullptr || input.width == 0 || input.height == 0 ||
            input.x >= input.width || input.y >= input.height ||
            input.componentsPerTexel == 0 || input.componentsPerTexel > 4 ||
            channelIndex >= input.componentsPerTexel) {
        return result;
    }

    size_t const pixelCount = static_cast<size_t>(input.width) * input.height;
    if (pixelCount > input.pixelByteCount / input.componentsPerTexel) {
        return result;
    }

    size_t const texelIndex =
            (static_cast<size_t>(input.y) * input.width + input.x) *
            input.componentsPerTexel;
    size_t const byteOffset = texelIndex + channelIndex;
    if (byteOffset >= input.pixelByteCount) {
        return result;
    }

    result.code = input.pixels[byteOffset];
    float const decoded = decodeUnit8(result.code, input.transfer);

    bool clamped = false;
    result.value = canonicalizeUnitScalar(decoded, &clamped);
    result.clamped = clamped;
    result.valid = std::isfinite(result.value) && result.value >= 0.0f && result.value <= 1.0f;
    return result;
}

MaterialParameterEquivalence::Report
MaterialParameterEquivalence::comparePair(PairInput const& input, float const tolerance) noexcept {
    Report report;
    report.tolerance = tolerance;
    report.constantFinite = std::isfinite(input.constantValue);
    report.constantValue = canonicalizeUnitScalar(
            input.constantValue, &report.constantClamped);

    TextureSample const texture = sampleTextureScalar8(input);
    report.textureValid = texture.valid;
    report.textureValue = texture.value;
    report.textureClamped = texture.clamped;

    if (!report.constantFinite || !report.textureValid) {
        report.absoluteError = 0.0f;
        report.equivalent = false;
        return report;
    }

    report.absoluteError = std::fabs(report.constantValue - report.textureValue);
    report.equivalent = report.absoluteError <= tolerance;
    return report;
}

MaterialParameterEquivalence::BatchReport
MaterialParameterEquivalence::evaluateBatch(
        PairInput const* const cases, size_t const count, float const tolerance) noexcept {
    BatchReport batch;
    if (cases == nullptr || count == 0) {
        return batch;
    }

    batch.materialCount = count;
    for (size_t i = 0; i < count; ++i) {
        Report const report = comparePair(cases[i], tolerance);
        batch.maximumAbsoluteError = std::max(batch.maximumAbsoluteError, report.absoluteError);

        if (!report.constantFinite || !report.textureValid) {
            ++batch.invalidCount;
        } else if (report.equivalent) {
            ++batch.equivalentCount;
        } else {
            ++batch.mismatchCount;
        }
    }

    batch.allEquivalent = batch.invalidCount == 0 && batch.mismatchCount == 0;
    return batch;
}

} // namespace filament
