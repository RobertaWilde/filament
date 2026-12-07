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

#ifndef IBL_SHCOMPRESSION_H
#define IBL_SHCOMPRESSION_H

#include <utils/compiler.h>

#include <math/vec3.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace filament {
namespace ibl {

/**
 * Compression and reconstruction of spherical-harmonics (SH) light probes.
 *
 * A probe stores `bands^2` RGB float3 coefficients. On memory-constrained targets the full
 * float representation is too large, so this class provides:
 *
 *  1. Band truncation: higher bands are simply dropped (reconstructed as 0).
 *  2. Quantization: each retained coefficient is encoded as a signed fixed-point integer with a
 *     configurable bit width (1..16). Values that do not fit are saturated, never wrapped.
 *  3. Boundary continuity: quantization scales (the dequantization denominator) are computed for
 *     a whole grid of probes and shared by every probe. Sharing the scale across grid cells is
 *     what prevents the dark seams that appear when each probe is quantized on its own.
 *
 * All routines are allocation-free on the hot path and safe to call on mobile CPUs.
 */
class UTILS_PUBLIC SHCompression {
public:
    static constexpr size_t MAX_BANDS = 3;
    static constexpr size_t MAX_COEFFICIENTS = MAX_BANDS * MAX_BANDS;
    static constexpr uint32_t MAX_QUANT_BITS = 16;

    /** How coefficients are encoded. */
    enum class QuantizationMode : uint8_t {
        /** No quantization: retained coefficients are kept as 32-bit floats. */
        FLOAT32,
        /** Signed fixed-point integers, bit width given by SHCompressionParams::quantBits. */
        SNORM
    };

    /** Compression parameters for one probe (or one shared grid configuration). */
    struct Params {
        /** Number of SH bands to keep, in [0, MAX_BANDS]. Bands >= this value are truncated. */
        uint8_t bands = MAX_BANDS;
        /** Quantization mode. */
        QuantizationMode mode = QuantizationMode::SNORM;
        /** Signed integer bit width in [1, MAX_QUANT_BITS], only used in SNORM mode. */
        uint8_t quantBits = 10;
    };

    /**
     * Per-color-channel dequantization scale shared across a probe grid.
     * A stored integer q reconstructs to `q * scale`.
     */
    struct Scale {
        math::float3 value = {};
    };

    /** One compressed probe. Coefficients are stored contiguously, band-major. */
    struct CompressedProbe {
        /** Number of retained coefficients (`params.bands^2`). */
        uint8_t coefficientCount = 0;
        /** Bit width actually used (32 in FLOAT32 mode). */
        uint8_t quantBits = 0;
        QuantizationMode mode = QuantizationMode::SNORM;
        /** Retained coefficients, quantized integers packed in the low bits of int32. */
        int32_t coefficients[MAX_COEFFICIENTS][3] = {};
    };

    /** Reconstruction error measured for a single probe/configuration pair. */
    struct ErrorMetrics {
        /** RMSE over every original coefficient (RGB), including truncated bands. */
        float coefficientRmse = 0.0f;
        /** Peak signal-to-noise ratio in dB derived from coefficientRmse. */
        float coefficientPsnr = 0.0f;
        /** RMSE of the reconstructed radiance over a sphere sampling. */
        float directionalRmse = 0.0f;
        /** PSNR in dB derived from directionalRmse. */
        float directionalPsnr = 0.0f;
    };

    /** One row of the required "probe / bands / quantization / reconstruction error" table. */
    struct ReportRow {
        uint32_t probeIndex = 0;
        Params params;
        /** Number of scalar int/float values stored per probe after compression. */
        uint32_t storedValues = 0;
        /** Compressed size in bytes. */
        uint32_t storedBytes = 0;
        ErrorMetrics error;
    };

    /** Full evaluation table for a grid of probes and a set of parameter configurations. */
    struct Report {
        std::vector<ReportRow> rows;
        /** Worst (largest) directional RMSE across every row. */
        float worstDirectionalRmse = 0.0f;
        /** Mean directional RMSE across every row. */
        float meanDirectionalRmse = 0.0f;
    };

    SHCompression() = delete;

    /** Number of coefficients (float3 triples) stored for the given band count. */
    static constexpr size_t getCoefficientCount(size_t bands) noexcept {
        return bands * bands;
    }

    /** Largest signed integer representable with `quantBits` bits. */
    static int32_t getMaxQuantizedValue(uint32_t quantBits) noexcept;

    /**
     * Computes the shared dequantization scale for a grid of probes.
     *
     * The scale is derived from the maximum absolute coefficient of every probe in the grid, so
     * the exact same scale is used on both sides of a grid seam. Passing a single probe is valid
     * and simply gives that probe its own scale.
     *
     * @param probes      Array of `probeCount * sourceBands^2` float3 coefficients, band-major.
     * @param probeCount  Number of probes in the grid.
     * @param sourceBands Band count of the uncompressed source, in [1, MAX_BANDS].
     * @param params      Compression parameters; only retained bands participate in the scale.
     */
    static Scale computeSharedScale(const math::float3* UTILS_RESTRICT probes,
            size_t probeCount, size_t sourceBands, const Params& params) noexcept;

    /**
     * Compresses one probe.
     *
     * @param source       Source coefficients, `sourceBands^2` float3 values, band-major.
     * @param sourceBands  Band count of the source, in [1, MAX_BANDS].
     * @param params       Compression parameters.
     * @param sharedScale  Grid-shared scale from computeSharedScale().
     * @param outProbe     Destination probe; previous content is overwritten.
     */
    static void compress(const math::float3* UTILS_RESTRICT source, size_t sourceBands,
            const Params& params, const Scale& sharedScale,
            CompressedProbe& UTILS_RESTRICT outProbe) noexcept;

    /**
     * Reconstructs one probe into `sourceBands^2` float3 coefficients.
     *
     * Truncated bands are written back as exactly 0, which keeps neighboring probes identical
     * past the truncation point and preserves boundary continuity.
     */
    static void reconstruct(const CompressedProbe& probe, const Scale& sharedScale,
            size_t sourceBands, math::float3* UTILS_RESTRICT outReconstructed) noexcept;

    /**
     * Reconstructs two probes sharing a grid edge and blends them with weights `w0`/`w1`.
     *
     * Because both probes use the same shared scale, the blend is performed in integer space and
     * introduces no per-probe quantization discontinuity: a point exactly on the seam evaluates
     * to the same value from either side. The weights need not be normalized beforehand.
     */
    static void reconstructBlended(const CompressedProbe& probe0,
            const CompressedProbe& probe1, const Scale& sharedScale, float weight0, float weight1,
            size_t sourceBands, math::float3* UTILS_RESTRICT outReconstructed) noexcept;

    /**
     * Evaluates reconstruction error of one probe against its uncompressed source.
     *
     * The directional metrics reconstruct radiance on a Fibonacci sphere; they are only defined
     * for band counts up to MAX_BANDS and degrade gracefully (0) otherwise.
     */
    static ErrorMetrics evaluate(const math::float3* UTILS_RESTRICT source,
            const math::float3* UTILS_RESTRICT reconstructed, size_t sourceBands,
            size_t retainedBands) noexcept;

    /**
     * Compresses and reconstructs every probe of a grid for every parameter configuration and
     * fills the required evaluation table. This is the bake-time entry point.
     *
     * @param probes       Array of `probeCount * sourceBands^2` float3 coefficients.
     * @param probeCount   Number of probes in the grid.
     * @param sourceBands  Band count of the uncompressed source, in [1, MAX_BANDS].
     * @param configs      Parameter configurations to evaluate (one column each).
     */
    static Report buildEvaluationReport(const math::float3* UTILS_RESTRICT probes,
            size_t probeCount, size_t sourceBands,
            const std::vector<Params>& configs);

    /**
     * Formats a report as a human-readable table with columns
     * "probe | bands | mode | bits | storedBytes | coefRMSE | coefPSNR | dirRMSE | dirPSNR".
     */
    static std::string reportToString(const Report& report);

    /**
     * Evaluates the real (orthonormal) SH basis up to MAX_BANDS at unit direction `direction`.
     * The returned array has `bands^2` entries using the same band-major indexing as CubemapSH.
     * Exposed for testing and directional error evaluation.
     */
    static void computeBasis(const math::float3& direction, size_t bands,
            float* UTILS_RESTRICT outBasis) noexcept;
};

} // namespace ibl
} // namespace filament

#endif /* IBL_SHCOMPRESSION_H */
