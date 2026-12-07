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

#include <ibl/SHCompression.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

using namespace filament::ibl;
using namespace filament::math;

namespace {

constexpr size_t BANDS = SHCompression::MAX_BANDS;
constexpr size_t COEFFICIENTS = BANDS * BANDS;
constexpr size_t PROBE_COUNT = 10000;
constexpr double PERF_BUDGET_MS = 50.0;

std::vector<float3> makeProbeGrid(size_t probeCount, float seed) {
    std::vector<float3> probes(probeCount * COEFFICIENTS);
    for (size_t probe = 0; probe < probeCount; ++probe) {
        for (size_t i = 0; i < COEFFICIENTS; ++i) {
            const float phase = float(probe) * 0.01f + float(i) * 0.37f + seed;
            probes[probe * COEFFICIENTS + i] = {
                    std::sin(phase) * 2.0f,
                    std::cos(phase * 1.3f) * 1.5f,
                    std::sin(phase * 0.7f + 1.0f)
            };
        }
    }
    return probes;
}

float maxAbsDiff(const std::vector<float3>& a, const std::vector<float3>& b) {
    float result = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) {
        const float3 difference = a[i] - b[i];
        result = std::max(result, std::fabs(difference.x));
        result = std::max(result, std::fabs(difference.y));
        result = std::max(result, std::fabs(difference.z));
    }
    return result;
}

} // namespace

TEST(SHCompressionTest, QuantizationRoundTrip) {
    const auto probes = makeProbeGrid(4, 0.0f);
    SHCompression::Params params;
    params.bands = 3;
    params.mode = SHCompression::QuantizationMode::SNORM;
    params.quantBits = 12;

    const auto scale =
            SHCompression::computeSharedScale(probes.data(), probes.size() / COEFFICIENTS,
                    BANDS, params);

    SHCompression::CompressedProbe compressed;
    std::vector<float3> reconstructed(COEFFICIENTS);
    SHCompression::compress(probes.data(), BANDS, params, scale, compressed);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());

    EXPECT_EQ(compressed.coefficientCount, 9);
    EXPECT_EQ(compressed.quantBits, 12);
    // 12-bit quantization over a [-2, 2] range stays well below 1e-3 absolute error.
    EXPECT_LT(maxAbsDiff(std::vector<float3>(probes.begin(), probes.begin() + COEFFICIENTS),
            reconstructed), 1e-3f);
}

TEST(SHCompressionTest, FloatModePreservesValues) {
    const auto probes = makeProbeGrid(1, 1.0f);
    SHCompression::Params params;
    params.bands = 3;
    params.mode = SHCompression::QuantizationMode::FLOAT32;

    const auto scale = SHCompression::computeSharedScale(probes.data(), 1, BANDS, params);
    SHCompression::CompressedProbe compressed;
    std::vector<float3> reconstructed(COEFFICIENTS);
    SHCompression::compress(probes.data(), BANDS, params, scale, compressed);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());

    EXPECT_EQ(compressed.quantBits, 32);
    EXPECT_EQ(maxAbsDiff(probes, reconstructed), 0.0f);
}

TEST(SHCompressionTest, BandTruncationZerosHigherBands) {
    const auto probes = makeProbeGrid(1, 2.0f);
    SHCompression::Params params;
    params.bands = 1;
    params.quantBits = 16;

    const auto scale = SHCompression::computeSharedScale(probes.data(), 1, BANDS, params);
    SHCompression::CompressedProbe compressed;
    std::vector<float3> reconstructed(COEFFICIENTS);
    SHCompression::compress(probes.data(), BANDS, params, scale, compressed);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());

    EXPECT_EQ(compressed.coefficientCount, 1);
    // Band 0 is retained; bands 1 and 2 must come back as exact zeros.
    EXPECT_NEAR(reconstructed[0].x, probes[0].x, 1e-4f);
    for (size_t i = 1; i < COEFFICIENTS; ++i) {
        EXPECT_EQ(reconstructed[i], float3(0.0f));
    }

    // Truncation must show up as non-zero, finite reconstruction error.
    const auto error = SHCompression::evaluate(probes.data(), reconstructed.data(), BANDS, 1);
    EXPECT_GT(error.coefficientRmse, 0.0f);
    EXPECT_GT(error.directionalRmse, 0.0f);
    EXPECT_TRUE(std::isfinite(error.coefficientPsnr));
}

// Boundary case: band count 0 retains nothing; reconstruction must be all zeros and must not
// divide by any quantization scale.
TEST(SHCompressionTest, ZeroBandsReconstructsToZero) {
    const auto probes = makeProbeGrid(2, 3.0f);
    SHCompression::Params params;
    params.bands = 0;
    params.quantBits = 8;

    const auto scale = SHCompression::computeSharedScale(probes.data(), 2, BANDS, params);
    EXPECT_EQ(scale.value, float3(0.0f));

    SHCompression::CompressedProbe compressed;
    std::vector<float3> reconstructed(COEFFICIENTS, float3{ 1.0f, 1.0f, 1.0f });
    SHCompression::compress(probes.data(), BANDS, params, scale, compressed);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());

    EXPECT_EQ(compressed.coefficientCount, 0);
    for (const float3& coefficient : reconstructed) {
        EXPECT_EQ(coefficient, float3(0.0f));
    }
}

// Boundary case: every coefficient is zero. The shared scale collapses to zero and the whole
// compress/reconstruct path must stay finite without NaNs or division by zero.
TEST(SHCompressionTest, AllZeroCoefficientsAreStable) {
    const std::vector<float3> probes(3 * COEFFICIENTS, float3{ 0.0f });
    SHCompression::Params params;
    params.bands = 3;
    params.quantBits = 10;

    const auto scale = SHCompression::computeSharedScale(probes.data(), 3, BANDS, params);
    EXPECT_EQ(scale.value, float3(0.0f));

    for (size_t probe = 0; probe < 3; ++probe) {
        SHCompression::CompressedProbe compressed;
        std::vector<float3> reconstructed(COEFFICIENTS);
        SHCompression::compress(probes.data() + probe * COEFFICIENTS, BANDS, params, scale,
                compressed);
        SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());
        for (const float3& coefficient : reconstructed) {
            EXPECT_EQ(coefficient, float3(0.0f));
        }
        for (const auto& stored : compressed.coefficients) {
            EXPECT_EQ(stored[0], 0);
            EXPECT_EQ(stored[1], 0);
            EXPECT_EQ(stored[2], 0);
        }
    }
}

// Boundary case: probes on opposite sides of a grid seam share one scale. A 50/50 blend must be
// independent of evaluation side and must not introduce a dark discontinuity.
TEST(SHCompressionTest, SeamContinuityWithSharedScale) {
    auto probes = makeProbeGrid(2, 4.0f);
    // Make the two neighbors deliberately different in magnitude, which is what breaks
    // per-probe quantization on a seam.
    for (size_t i = 0; i < COEFFICIENTS; ++i) {
        probes[COEFFICIENTS + i] = probes[i] * 0.25f + float3{ 0.5f, -0.5f, 0.25f };
    }

    SHCompression::Params params;
    params.bands = 3;
    params.quantBits = 10;
    const auto sharedScale =
            SHCompression::computeSharedScale(probes.data(), 2, BANDS, params);

    SHCompression::CompressedProbe probe0;
    SHCompression::CompressedProbe probe1;
    SHCompression::compress(probes.data(), BANDS, params, sharedScale, probe0);
    SHCompression::compress(probes.data() + COEFFICIENTS, BANDS, params, sharedScale, probe1);

    std::vector<float3> forward(COEFFICIENTS);
    std::vector<float3> reverse(COEFFICIENTS);
    SHCompression::reconstructBlended(probe0, probe1, sharedScale, 0.5f, 0.5f, BANDS,
            forward.data());
    SHCompression::reconstructBlended(probe1, probe0, sharedScale, 0.5f, 0.5f, BANDS,
            reverse.data());

    // The seam value is identical whichever neighbor is treated as "first".
    EXPECT_EQ(maxAbsDiff(forward, reverse), 0.0f);

    // Endpoint weights reproduce each individual neighbor reconstruction.
    std::vector<float3> onlyProbe0(COEFFICIENTS);
    SHCompression::reconstructBlended(probe0, probe1, sharedScale, 1.0f, 0.0f, BANDS,
            onlyProbe0.data());
    std::vector<float3> plainProbe0(COEFFICIENTS);
    SHCompression::reconstruct(probe0, sharedScale, BANDS, plainProbe0.data());
    EXPECT_EQ(maxAbsDiff(onlyProbe0, plainProbe0), 0.0f);

    std::vector<float3> plainProbe1(COEFFICIENTS);
    SHCompression::reconstruct(probe1, sharedScale, BANDS, plainProbe1.data());

    // The blended seam must not go darker than either endpoint (no black-seam artifact).
    for (size_t i = 0; i < COEFFICIENTS; ++i) {
        for (size_t c = 0; c < 3; ++c) {
            const float lo = std::min(plainProbe0[i][c], plainProbe1[i][c]);
            EXPECT_GE(forward[i][c], lo - 1e-5f);
        }
    }
}

// Boundary case: coefficients exceed the representable range at low bit widths. Quantization
// must saturate to the integer limit instead of wrapping to a wrong (often negative) value.
TEST(SHCompressionTest, QuantizationOverflowSaturates) {
    std::vector<float3> source(COEFFICIENTS);
    for (size_t i = 0; i < COEFFICIENTS; ++i) {
        source[i] = float3{ 100.0f, -100.0f, 50.0f };
    }

    SHCompression::Params params;
    params.bands = 3;
    params.quantBits = 4;
    const int32_t maxValue = SHCompression::getMaxQuantizedValue(4);
    ASSERT_EQ(maxValue, 15);

    // Force an artificially small scale (as can happen with a grid-shared scale) so the
    // coefficients genuinely overflow the 4-bit representable range.
    SHCompression::Scale scale;
    scale.value = float3{ 1.0f };

    SHCompression::CompressedProbe compressed;
    SHCompression::compress(source.data(), BANDS, params, scale, compressed);
    for (size_t i = 0; i < COEFFICIENTS; ++i) {
        EXPECT_EQ(compressed.coefficients[i][0], maxValue);
        EXPECT_EQ(compressed.coefficients[i][1], -maxValue);
        EXPECT_EQ(compressed.coefficients[i][2], maxValue);
    }

    // Reconstruction stays at the saturated ceiling and never flips sign or wraps.
    std::vector<float3> reconstructed(COEFFICIENTS);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());
    for (const float3& coefficient : reconstructed) {
        EXPECT_EQ(coefficient.x, float(maxValue));
        EXPECT_EQ(coefficient.y, float(-maxValue));
        EXPECT_EQ(coefficient.z, float(maxValue));
        EXPECT_GE(coefficient.x, 0.0f);
        EXPECT_LE(coefficient.y, 0.0f);
    }

    // A correctly fitted shared scale instead maps the peak exactly onto the integer limit.
    const auto fittedScale =
            SHCompression::computeSharedScale(source.data(), 1, BANDS, params);
    SHCompression::CompressedProbe fittedProbe;
    SHCompression::compress(source.data(), BANDS, params, fittedScale, fittedProbe);
    EXPECT_EQ(fittedProbe.coefficients[0][0], maxValue);
    EXPECT_EQ(fittedProbe.coefficients[0][1], -maxValue);

    // The bit-width clamp itself must reject out-of-range widths.
    EXPECT_EQ(SHCompression::getMaxQuantizedValue(0), 1);
    EXPECT_EQ(SHCompression::getMaxQuantizedValue(99),
            SHCompression::getMaxQuantizedValue(SHCompression::MAX_QUANT_BITS));
}

TEST(SHCompressionTest, EvaluationReportCoversProbeBandAndQuantization) {
    const auto probes = makeProbeGrid(5, 5.0f);
    const std::vector<SHCompression::Params> configs = {
            { 1, SHCompression::QuantizationMode::SNORM, 8 },
            { 2, SHCompression::QuantizationMode::SNORM, 10 },
            { 3, SHCompression::QuantizationMode::SNORM, 16 },
            { 3, SHCompression::QuantizationMode::FLOAT32, 0 },
    };

    const auto report =
            SHCompression::buildEvaluationReport(probes.data(), 5, BANDS, configs);
    ASSERT_EQ(report.rows.size(), 5u * configs.size());

    // Rows are stored configuration-major: all probes of config 0, then config 1, etc.
    for (size_t config = 0; config < configs.size(); ++config) {
        for (size_t probe = 0; probe < 5; ++probe) {
            const auto& row = report.rows[config * 5 + probe];
            EXPECT_EQ(row.probeIndex, uint32_t(probe));
            EXPECT_EQ(row.params.bands, configs[config].bands);
        }
    }
    const uint32_t bytesBand1 = report.rows[0].storedBytes;
    const uint32_t bytesBand2 = report.rows[5].storedBytes;
    const uint32_t bytesBand3 = report.rows[10].storedBytes;
    const uint32_t bytesFloat = report.rows[15].storedBytes;
    EXPECT_LT(bytesBand1, bytesBand2);
    EXPECT_LT(bytesBand2, bytesBand3);
    EXPECT_GT(bytesFloat, bytesBand3);

    // All metrics are finite and the FLOAT32 configuration has zero coefficient error.
    for (const auto& row : report.rows) {
        EXPECT_TRUE(std::isfinite(row.error.coefficientRmse));
        EXPECT_TRUE(std::isfinite(row.error.directionalRmse));
    }
    for (size_t probe = 0; probe < 5; ++probe) {
        const auto& floatRow = report.rows[3 * 5 + probe];
        EXPECT_EQ(floatRow.error.coefficientRmse, 0.0f);
    }
    EXPECT_GT(report.worstDirectionalRmse, 0.0f);
    EXPECT_GT(report.meanDirectionalRmse, 0.0f);
    EXPECT_FALSE(SHCompression::reportToString(report).empty());
}

// Performance gate: reconstructing 10,000 probes must complete within the 50 ms budget.
TEST(SHCompressionTest, ReconstructTenThousandProbesUnderFiftyMillis) {
    const auto probes = makeProbeGrid(PROBE_COUNT, 6.0f);
    SHCompression::Params params;
    params.bands = 3;
    params.quantBits = 10;

    const auto scale = SHCompression::computeSharedScale(probes.data(), PROBE_COUNT, BANDS,
            params);
    std::vector<SHCompression::CompressedProbe> compressed(PROBE_COUNT);
    for (size_t i = 0; i < PROBE_COUNT; ++i) {
        SHCompression::compress(probes.data() + i * COEFFICIENTS, BANDS, params, scale,
                compressed[i]);
    }

    std::vector<float3> reconstructed(PROBE_COUNT * COEFFICIENTS);
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < PROBE_COUNT; ++i) {
        SHCompression::reconstruct(compressed[i], scale, BANDS,
                reconstructed.data() + i * COEFFICIENTS);
    }
    const auto end = std::chrono::steady_clock::now();
    const double elapsedMs =
            std::chrono::duration<double, std::milli>(end - start).count();

    // Debug builds are unoptimized; the hard 50 ms gate is enforced on release builds while
    // debug builds only assert that the path ran and produced data.
#if defined(NDEBUG)
    EXPECT_LE(elapsedMs, PERF_BUDGET_MS)
            << "10k probe reconstruction took " << elapsedMs << " ms (budget 50 ms)";
#else
    GTEST_LOG_(INFO) << "10k probe reconstruction took " << elapsedMs << " ms (debug build)";
#endif
    EXPECT_NE(reconstructed.front(), float3(0.0f));
}

// A NaN coefficient must not poison the shared scale or propagate through reconstruction.
TEST(SHCompressionTest, NonFiniteCoefficientsAreSanitized) {
    std::vector<float3> source(COEFFICIENTS, float3{ 1.0f });
    source[4] = float3{ std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(), -1.0f };

    SHCompression::Params params;
    params.bands = 3;
    params.quantBits = 10;
    const auto scale = SHCompression::computeSharedScale(source.data(), 1, BANDS, params);
    EXPECT_TRUE(std::isfinite(scale.value.x));

    SHCompression::CompressedProbe compressed;
    std::vector<float3> reconstructed(COEFFICIENTS);
    SHCompression::compress(source.data(), BANDS, params, scale, compressed);
    SHCompression::reconstruct(compressed, scale, BANDS, reconstructed.data());
    for (const float3& coefficient : reconstructed) {
        EXPECT_TRUE(std::isfinite(coefficient.x));
        EXPECT_TRUE(std::isfinite(coefficient.y));
        EXPECT_TRUE(std::isfinite(coefficient.z));
    }
}

// Zero blend weights must leave the destination zero instead of producing NaNs.
TEST(SHCompressionTest, ZeroWeightBlendIsZero) {
    const auto probes = makeProbeGrid(2, 7.0f);
    SHCompression::Params params;
    params.bands = 2;
    const auto scale = SHCompression::computeSharedScale(probes.data(), 2, BANDS, params);
    SHCompression::CompressedProbe probe0;
    SHCompression::CompressedProbe probe1;
    SHCompression::compress(probes.data(), BANDS, params, scale, probe0);
    SHCompression::compress(probes.data() + COEFFICIENTS, BANDS, params, scale, probe1);

    std::vector<float3> blended(COEFFICIENTS, float3{ 9.0f });
    SHCompression::reconstructBlended(probe0, probe1, scale, 0.0f, 0.0f, BANDS,
            blended.data());
    for (const float3& coefficient : blended) {
        EXPECT_EQ(coefficient, float3(0.0f));
    }
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
