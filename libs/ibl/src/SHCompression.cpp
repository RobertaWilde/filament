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

#include <math/scalar.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>

namespace filament {
namespace ibl {

using namespace math;

namespace {

constexpr uint32_t DIRECTION_SAMPLE_COUNT = 256;

// A scale of exactly 0 means every retained coefficient was 0 (or no band is retained).
// Quantization is disabled in that case to avoid dividing by zero.
constexpr float ZERO_SCALE_EPSILON = 1e-30f;

uint8_t clampBands(size_t bands) noexcept {
    return uint8_t(std::min(bands, SHCompression::MAX_BANDS));
}

uint8_t clampQuantBits(uint32_t bits) noexcept {
    return uint8_t(std::max(uint32_t(1), std::min(bits, SHCompression::MAX_QUANT_BITS)));
}

float maxAbsComponent(float3 v) noexcept {
    // NaNs are treated as 0 so a single bad coefficient cannot poison the grid-shared scale.
    const float ax = std::isfinite(v.x) ? std::fabs(v.x) : 0.0f;
    const float ay = std::isfinite(v.y) ? std::fabs(v.y) : 0.0f;
    const float az = std::isfinite(v.z) ? std::fabs(v.z) : 0.0f;
    return std::max(ax, std::max(ay, az));
}

float toPsnr(float rmse, float peak) noexcept {
    if (rmse <= std::numeric_limits<float>::epsilon()) {
        return std::numeric_limits<float>::infinity();
    }
    return 20.0f * std::log10(peak / rmse);
}

// Fibonacci-sphere direction, uniformly distributed over the sphere.
float3 fibonacciDirection(uint32_t i, uint32_t count) noexcept {
    const float goldenAngle = float(F_TAU) * (std::sqrt(5.0f) - 1.0f) * 0.5f;
    const float z = 1.0f - (2.0f * float(i) + 1.0f) / float(count);
    const float radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
    const float theta = goldenAngle * float(i);
    return { radius * std::cos(theta), radius * std::sin(theta), z };
}

} // namespace

int32_t SHCompression::getMaxQuantizedValue(uint32_t quantBits) noexcept {
    const uint32_t bits = std::max(uint32_t(1), std::min(quantBits, MAX_QUANT_BITS));
    return int32_t((uint32_t(1) << bits) - 1u);
}

SHCompression::Scale SHCompression::computeSharedScale(const float3* UTILS_RESTRICT probes,
        size_t probeCount, size_t sourceBands, const Params& params) noexcept {
    Scale scale;
    const uint8_t bands = clampBands(params.bands);
    const size_t retained = getCoefficientCount(bands);
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    const size_t readCount = std::min(retained, sourceCount);

    float peak = 0.0f;
    for (size_t probe = 0; probe < probeCount; ++probe) {
        const float3* current = probes + probe * sourceCount;
        for (size_t i = 0; i < readCount; ++i) {
            peak = std::max(peak, maxAbsComponent(current[i]));
        }
    }

    if (params.mode == QuantizationMode::SNORM && retained > 0 && peak > ZERO_SCALE_EPSILON) {
        const float maxValue = float(getMaxQuantizedValue(clampQuantBits(params.quantBits)));
        const float value = peak / maxValue;
        scale.value = { value, value, value };
    }
    return scale;
}

void SHCompression::compress(const float3* UTILS_RESTRICT source, size_t sourceBands,
        const Params& params, const Scale& sharedScale,
        CompressedProbe& UTILS_RESTRICT outProbe) noexcept {
    const uint8_t bands = clampBands(params.bands);
    const size_t retained = getCoefficientCount(bands);
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    const size_t writeCount = std::min(retained, sourceCount);

    outProbe = {};
    outProbe.coefficientCount = uint8_t(retained);
    outProbe.mode = params.mode;

    if (params.mode == QuantizationMode::FLOAT32) {
        // Store the raw float bit pattern in the int32 payload.
        outProbe.quantBits = 32;
        for (size_t i = 0; i < writeCount; ++i) {
            for (size_t c = 0; c < 3; ++c) {
                const float value = source[i][c];
                std::memcpy(&outProbe.coefficients[i][c], &value, sizeof(float));
            }
        }
        return;
    }

    const uint8_t bits = clampQuantBits(params.quantBits);
    const int32_t maxValue = getMaxQuantizedValue(bits);
    outProbe.quantBits = bits;

    for (size_t i = 0; i < writeCount; ++i) {
        for (size_t c = 0; c < 3; ++c) {
            const float scale = sharedScale.value[c];
            if (std::fabs(scale) < ZERO_SCALE_EPSILON) {
                outProbe.coefficients[i][c] = 0;
                continue;
            }
            // Quantize with rounding, then saturate. Saturation is the explicit handling of
            // quantization overflow: out-of-range coefficients clamp instead of wrapping.
            const float raw = std::isfinite(source[i][c]) ? source[i][c] : 0.0f;
            float normalized = std::nearbyint(raw / scale);
            normalized = clamp(normalized, float(-maxValue), float(maxValue));
            outProbe.coefficients[i][c] = int32_t(normalized);
        }
    }
}

void SHCompression::reconstruct(const CompressedProbe& probe, const Scale& sharedScale,
        size_t sourceBands, float3* UTILS_RESTRICT outReconstructed) noexcept {
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    const size_t retained = std::min<size_t>(probe.coefficientCount, sourceCount);

    // Zero the whole destination first: truncated bands must come back as exactly 0 so that
    // adjacent probes stay continuous past the truncation band.
    for (size_t i = 0; i < sourceCount; ++i) {
        outReconstructed[i] = {};
    }

    if (probe.mode == QuantizationMode::FLOAT32) {
        for (size_t i = 0; i < retained; ++i) {
            for (size_t c = 0; c < 3; ++c) {
                float value;
                std::memcpy(&value, &probe.coefficients[i][c], sizeof(float));
                outReconstructed[i][c] = value;
            }
        }
        return;
    }

    for (size_t i = 0; i < retained; ++i) {
        for (size_t c = 0; c < 3; ++c) {
            outReconstructed[i][c] = probe.coefficients[i][c] * sharedScale.value[c];
        }
    }
}

void SHCompression::reconstructBlended(const CompressedProbe& probe0,
        const CompressedProbe& probe1, const Scale& sharedScale, float weight0, float weight1,
        size_t sourceBands, float3* UTILS_RESTRICT outReconstructed) noexcept {
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    for (size_t i = 0; i < sourceCount; ++i) {
        outReconstructed[i] = {};
    }

    const size_t retained0 = std::min<size_t>(probe0.coefficientCount, sourceCount);
    const size_t retained1 = std::min<size_t>(probe1.coefficientCount, sourceCount);
    const size_t retained = std::max(retained0, retained1);
    const float weightSum = weight0 + weight1;
    if (weightSum <= ZERO_SCALE_EPSILON) {
        return;
    }
    const float normalized0 = weight0 / weightSum;
    const float normalized1 = weight1 / weightSum;

    for (size_t i = 0; i < retained; ++i) {
        for (size_t c = 0; c < 3; ++c) {
            float value0 = 0.0f;
            float value1 = 0.0f;
            if (i < retained0) {
                if (probe0.mode == QuantizationMode::FLOAT32) {
                    std::memcpy(&value0, &probe0.coefficients[i][c], sizeof(float));
                } else {
                    // Keep the blend in quantized (integer) space while the scale is shared,
                    // so a 50/50 seam evaluates identically from either side.
                    value0 = float(probe0.coefficients[i][c]) * sharedScale.value[c];
                }
            }
            if (i < retained1) {
                if (probe1.mode == QuantizationMode::FLOAT32) {
                    std::memcpy(&value1, &probe1.coefficients[i][c], sizeof(float));
                } else {
                    value1 = float(probe1.coefficients[i][c]) * sharedScale.value[c];
                }
            }
            outReconstructed[i][c] = value0 * normalized0 + value1 * normalized1;
        }
    }
}

void SHCompression::computeBasis(const float3& direction, size_t bands,
        float* UTILS_RESTRICT outBasis) noexcept {
    const size_t count = getCoefficientCount(clampBands(bands));
    for (size_t i = 0; i < count; ++i) {
        outBasis[i] = 0.0f;
    }
    if (count == 0) {
        return;
    }

    // Orthonormal real spherical harmonics (Ramamoorthi/Kautz convention), band-major index
    // i = l*(l+1) + m with m in [-l, l], matching CubemapSH::getShIndex().
    const float x = direction.x;
    const float y = direction.y;
    const float z = direction.z;
    const float xx = x * x;
    const float yy = y * y;
    const float zz = z * z;

    outBasis[0] = 0.28209479177387814f; // Y_0^0 = 1/(2 sqrt(pi))
    if (count < 4) {
        return;
    }

    const float sqrt3 = 0.4886025119029199f;  // sqrt(3)/(2 sqrt(pi))
    outBasis[1] = -sqrt3 * y;                 // Y_1^-1
    outBasis[2] = sqrt3 * z;                  // Y_1^0
    outBasis[3] = -sqrt3 * x;                 // Y_1^1
    if (count < 9) {
        return;
    }

    const float sqrt15 = 0.31539156525252005f; // sqrt(15)/(2 sqrt(pi))
    const float sqrt5 = 0.15229098037477016f;  // sqrt(5)/(4 sqrt(pi))
    const float sqrt15_8 = 0.27313710764801977f; // sqrt(15/pi)/4
    outBasis[4] = sqrt15 * x * y;              // Y_2^-2
    outBasis[5] = -sqrt15 * y * z;             // Y_2^-1
    outBasis[6] = sqrt5 * (3.0f * zz - 1.0f);  // Y_2^0
    outBasis[7] = -sqrt15 * x * z;             // Y_2^1
    outBasis[8] = sqrt15_8 * (xx - yy);        // Y_2^2
}

SHCompression::ErrorMetrics SHCompression::evaluate(const float3* UTILS_RESTRICT source,
        const float3* UTILS_RESTRICT reconstructed, size_t sourceBands,
        size_t retainedBands) noexcept {
    ErrorMetrics metrics;
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    if (sourceCount == 0) {
        return metrics;
    }

    double squaredError = 0.0;
    float peak = 0.0f;
    for (size_t i = 0; i < sourceCount; ++i) {
        const float3 difference = reconstructed[i] - source[i];
        squaredError += double(dot(difference, difference));
        peak = std::max(peak, maxAbsComponent(source[i]));
    }
    const float scalarCount = float(sourceCount * 3);
    metrics.coefficientRmse = float(std::sqrt(squaredError / scalarCount));
    metrics.coefficientPsnr = toPsnr(metrics.coefficientRmse, std::max(peak, 1.0f));

    // Directional error on a Fibonacci sphere. The reference always uses every source band,
    // while the reconstruction only contributes its retained bands, so truncation (including
    // the zero-band case) is charged correctly against the configuration.
    const size_t evalBands = clampBands(sourceBands);
    const size_t retainedCount = getCoefficientCount(clampBands(retainedBands));
    float basis[MAX_COEFFICIENTS];
    double directionalSquaredError = 0.0;
    float directionalPeak = 0.0f;
    for (uint32_t sample = 0; sample < DIRECTION_SAMPLE_COUNT; ++sample) {
        const float3 direction = fibonacciDirection(sample, DIRECTION_SAMPLE_COUNT);
        computeBasis(direction, evalBands, basis);

        float3 sourceRadiance = {};
        float3 reconstructedRadiance = {};
        for (size_t i = 0; i < sourceCount; ++i) {
            sourceRadiance += source[i] * basis[i];
            if (i < retainedCount) {
                reconstructedRadiance += reconstructed[i] * basis[i];
            }
        }
        const float3 difference = reconstructedRadiance - sourceRadiance;
        directionalSquaredError += double(dot(difference, difference));
        directionalPeak = std::max(directionalPeak, maxAbsComponent(sourceRadiance));
    }
    metrics.directionalRmse =
            float(std::sqrt(directionalSquaredError / (DIRECTION_SAMPLE_COUNT * 3)));
    metrics.directionalPsnr =
            toPsnr(metrics.directionalRmse, std::max(directionalPeak, 1.0f));
    return metrics;
}

namespace {

std::string psnrToString(float psnr) {
    std::ostringstream value;
    if (!std::isfinite(psnr)) {
        value << std::setw(10) << "inf";
        return value.str();
    }
    value << std::fixed << std::setw(10) << std::setprecision(3) << psnr;
    return value.str();
}

uint32_t storedBytesFor(const SHCompression::Params& params) noexcept {
    const size_t coefficients = SHCompression::getCoefficientCount(clampBands(params.bands));
    const uint32_t scalarCount = uint32_t(coefficients * 3);
    if (params.mode == SHCompression::QuantizationMode::FLOAT32) {
        return scalarCount * uint32_t(sizeof(float));
    }
    const uint32_t bits = clampQuantBits(params.quantBits);
    return (scalarCount * bits + 7u) / 8u;
}

} // namespace

SHCompression::Report SHCompression::buildEvaluationReport(const float3* UTILS_RESTRICT probes,
        size_t probeCount, size_t sourceBands, const std::vector<Params>& configs) {
    Report report;
    const size_t sourceCount = getCoefficientCount(clampBands(sourceBands));
    report.rows.reserve(probeCount * configs.size());

    std::vector<CompressedProbe> compressed(probeCount);
    std::vector<float3> reconstructed(sourceCount);

    double directionalRmseSum = 0.0;
    size_t directionalRmseCount = 0;

    for (const Params& params : configs) {
        // One scale per configuration, shared by the whole grid: this is what keeps the
        // quantization continuous across probe boundaries.
        const Scale sharedScale =
                computeSharedScale(probes, probeCount, sourceBands, params);

        for (size_t probe = 0; probe < probeCount; ++probe) {
            const float3* source = probes + probe * sourceCount;
            compress(source, sourceBands, params, sharedScale, compressed[probe]);
            reconstruct(compressed[probe], sharedScale, sourceBands, reconstructed.data());

            ReportRow row;
            row.probeIndex = uint32_t(probe);
            row.params = params;
            row.storedValues = uint32_t(
                    getCoefficientCount(clampBands(params.bands)) * 3);
            row.storedBytes = storedBytesFor(params);
            row.error = evaluate(source, reconstructed.data(), sourceBands, params.bands);

            report.worstDirectionalRmse =
                    std::max(report.worstDirectionalRmse, row.error.directionalRmse);
            directionalRmseSum += row.error.directionalRmse;
            ++directionalRmseCount;
            report.rows.push_back(row);
        }
    }

    if (directionalRmseCount > 0) {
        report.meanDirectionalRmse = float(directionalRmseSum / directionalRmseCount);
    }
    return report;
}

std::string SHCompression::reportToString(const Report& report) {
    std::ostringstream out;
    out << "SH compression evaluation: " << report.rows.size() << " rows\n";
    out << "  probe | bands | mode   | bits | bytes | coefRMSE   | coefPSNR   | dirRMSE    |"
           " dirPSNR\n";
    out << "  ------+-------+--------+------+-------+------------+------------+------------+"
           "--------\n";
    out << std::fixed;
    for (const ReportRow& row : report.rows) {
        const char* modeName = row.params.mode == QuantizationMode::FLOAT32 ? "f32 " : "snrm";
        const uint32_t bits = row.params.mode == QuantizationMode::FLOAT32
                ? 32u : clampQuantBits(row.params.quantBits);
        out << "  " << std::setw(5) << row.probeIndex
            << " | " << std::setw(5) << int(clampBands(row.params.bands))
            << " | " << modeName
            << " | " << std::setw(4) << bits
            << " | " << std::setw(5) << row.storedBytes
            << " | " << std::setw(10) << std::setprecision(6) << row.error.coefficientRmse
            << " | " << std::setw(10) << std::setprecision(6) << row.error.directionalRmse
            << " | " << psnrToString(row.error.coefficientPsnr)
            << " | " << psnrToString(row.error.directionalPsnr)
            << '\n';
    }
    out << "  worst directional RMSE: " << report.worstDirectionalRmse
        << ", mean: " << report.meanDirectionalRmse << '\n';
    return out.str();
}

} // namespace ibl
} // namespace filament
