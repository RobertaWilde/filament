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

#ifndef TNT_FILAMENT_DETAILS_MATERIALPARAMETEREQUIVALENCE_H
#define TNT_FILAMENT_DETAILS_MATERIALPARAMETEREQUIVALENCE_H

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace filament {

/**
 * Compares scalar material parameters supplied as a uniform constant with the
 * same value stored in an 8-bit texture.
 *
 * Metallic, roughness and ambient occlusion maps are data maps: their texels
 * are linear values in [0, 1]. A color texture that was encoded as sRGB must
 * be declared as SRGB here and decoded before comparison; treating encoded
 * bytes as linear is the common source of "the same metallic value renders
 * differently" asset mismatches.
 *
 * The API is stateless and does not allocate, so it can be used by batch asset
 * audits and by tests covering thousands of materials.
 */
class MaterialParameterEquivalence {
public:
    enum class TransferFunction : uint8_t {
        LINEAR,
        SRGB,
    };

    enum class TextureChannel : uint8_t {
        RED = 0,
        GREEN = 1,
        BLUE = 2,
        ALPHA = 3,
    };

    // One U8 normalized code is the finest step produced by an R8/RGBA8 data
    // texture. Quantization around a requested value is at most half a step.
    static constexpr float DEFAULT_TOLERANCE = 1.0f / 255.0f;
    static constexpr float U8_QUANTIZATION_STEP = 1.0f / 255.0f;

    struct TextureSample {
        float value = 0.0f;
        uint8_t code = 0;
        bool valid = false;
        bool clamped = false;
    };

    struct PairInput {
        float constantValue = 0.0f;
        uint8_t const* pixels = nullptr;
        size_t pixelByteCount = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t componentsPerTexel = 1;
        TextureChannel channel = TextureChannel::RED;
        TransferFunction transfer = TransferFunction::LINEAR;
    };

    struct Report {
        float constantValue = 0.0f;
        float textureValue = 0.0f;
        float absoluteError = 0.0f;
        float tolerance = DEFAULT_TOLERANCE;
        bool constantFinite = false;
        bool constantClamped = false;
        bool textureValid = false;
        bool textureClamped = false;
        bool equivalent = false;
    };

    struct BatchReport {
        size_t materialCount = 0;
        size_t equivalentCount = 0;
        size_t mismatchCount = 0;
        size_t invalidCount = 0;
        float maximumAbsoluteError = 0.0f;
        bool allEquivalent = false;
    };

    // Canonicalizes a physical unit scalar. Non-finite values become zero and
    // the optional clamped flag reports that the input was outside [0, 1].
    static float canonicalizeUnitScalar(float value, bool* clamped = nullptr) noexcept {
        if (clamped != nullptr) {
            *clamped = false;
        }
        if (!std::isfinite(value)) {
            if (clamped != nullptr) {
                *clamped = true;
            }
            return 0.0f;
        }
        if (value < 0.0f) {
            if (clamped != nullptr) {
                *clamped = true;
            }
            return 0.0f;
        }
        if (value > 1.0f) {
            if (clamped != nullptr) {
                *clamped = true;
            }
            return 1.0f;
        }
        return value;
    }

    // Quantizes a canonical [0, 1] value to the nearest unsigned normalized
    // 8-bit code. Out-of-range and non-finite values saturate to 0 or 255.
    static uint8_t quantizeUnit8(float value) noexcept;

    // Decodes an unsigned normalized 8-bit texel using the declared transfer.
    static float decodeUnit8(uint8_t code, TransferFunction transfer) noexcept;

    static float srgbToLinear(float encoded) noexcept;
    static float linearToSrgb(float linear) noexcept;

    static TextureSample sampleTextureScalar8(PairInput const& input) noexcept;

    static Report comparePair(PairInput const& input,
            float tolerance = DEFAULT_TOLERANCE) noexcept;

    // Evaluates an array of independent constant/texture pairs. The function
    // never throws and counts malformed pairs instead of aborting the batch.
    static BatchReport evaluateBatch(PairInput const* cases, size_t count,
            float tolerance = DEFAULT_TOLERANCE) noexcept;
};

} // namespace filament

#endif // TNT_FILAMENT_DETAILS_MATERIALPARAMETEREQUIVALENCE_H
