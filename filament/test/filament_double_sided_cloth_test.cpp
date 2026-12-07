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

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

using namespace filament;

namespace {

using Entry = DoubleSidedCloth::TableEntry;
using Face = DoubleSidedCloth::FaceOrientation;

constexpr math::float3 VIEW{0.0f, 0.0f, 1.0f};
constexpr math::float3 FRONT_NORMAL{0.0f, 0.0f, 1.0f};
constexpr math::float3 BACK_NORMAL{0.0f, 0.0f, -1.0f};

} // namespace

// Boundary 1: thickness == 0 must transmit fully (sheer fabric), while a
// thick fabric attenuates transmission toward zero.
TEST(DoubleSidedClothTest, ZeroThicknessTransmitsFully) {
    EXPECT_FLOAT_EQ(DoubleSidedCloth::computeTransmission(0.0f), 1.0f);

    float const thick = DoubleSidedCloth::computeTransmission(1.0f);
    EXPECT_GT(thick, 0.0f);
    EXPECT_LT(thick, 1.0f);

    // Negative thickness is invalid and must never exceed the zero case.
    EXPECT_FLOAT_EQ(DoubleSidedCloth::computeTransmission(-1.0f), 1.0f);
}

// Boundary 2: a degenerate normal is rebuilt into a unit-length vector that
// keeps shading finite instead of propagating NaNs.
TEST(DoubleSidedClothTest, DegenerateNormalIsRebuilt) {
    math::float3 const rebuilt =
            DoubleSidedCloth::sanitizeNormal(math::float3{}, VIEW);
    EXPECT_NEAR(length(rebuilt), 1.0f, DoubleSidedCloth::NORMAL_EPSILON);
    EXPECT_TRUE(std::isfinite(rebuilt.x));
    EXPECT_TRUE(std::isfinite(rebuilt.y));
    EXPECT_TRUE(std::isfinite(rebuilt.z));
    // The fallback is perpendicular to the view direction.
    EXPECT_NEAR(dot(rebuilt, VIEW), 0.0f, DoubleSidedCloth::NORMAL_EPSILON);

    // A valid normal is preserved and normalized.
    math::float3 const valid =
            DoubleSidedCloth::sanitizeNormal(math::float3(0.0f, 0.0f, 2.0f), VIEW);
    EXPECT_NEAR(length(valid), 1.0f, DoubleSidedCloth::NORMAL_EPSILON);
}

// Boundary 3: a single-sided material cannot be forced into double-sided mode.
TEST(DoubleSidedClothTest, SingleSidedMaterialCannotBeForcedDoubleSided) {
    EXPECT_FALSE(DoubleSidedCloth::validateDoubleSidedRequest(
            /*capability*/ false, /*requested*/ true));
    EXPECT_TRUE(DoubleSidedCloth::validateDoubleSidedRequest(
            /*capability*/ false, /*requested*/ false));
    EXPECT_TRUE(DoubleSidedCloth::validateDoubleSidedRequest(
            /*capability*/ true, /*requested*/ true));
    EXPECT_TRUE(DoubleSidedCloth::validateDoubleSidedRequest(
            /*capability*/ true, /*requested*/ false));

    math::float3 shadingNormal;
    Entry const entry = DoubleSidedCloth::evaluate(
            Shading::CLOTH, /*capability*/ false, /*enabled*/ true,
            Face::BACK, /*thickness*/ 0.2f, BACK_NORMAL, VIEW, shadingNormal);
    EXPECT_FALSE(entry.doubleSidedEnabled);
    EXPECT_FALSE(entry.flipNormal);
    EXPECT_FLOAT_EQ(entry.transmission, 0.0f);
}

// Boundary 4: the transmission coefficient is always clamped to [0, 1].
TEST(DoubleSidedClothTest, TransmissionNeverExceedsOne) {
    for (float thickness : {-10.0f, -1.0f, 0.0f, 0.5f, 1.0f, 5.0f, 100.0f}) {
        float const transmission =
                DoubleSidedCloth::computeTransmission(thickness);
        EXPECT_GE(transmission, 0.0f);
        EXPECT_LE(transmission, 1.0f);
    }
}

// The full decision table: a back face of a double-sided cloth flips the
// normal toward the viewer and keeps thickness-based transmission.
TEST(DoubleSidedClothTest, BackFaceFlipsNormalAndKeepsTransmission) {
    math::float3 shadingNormal;
    Entry const back = DoubleSidedCloth::evaluate(
            Shading::CLOTH, /*capability*/ true, /*enabled*/ true,
            Face::BACK, /*thickness*/ 0.0f, BACK_NORMAL, VIEW, shadingNormal);
    EXPECT_TRUE(back.doubleSidedEnabled);
    EXPECT_TRUE(back.flipNormal);
    EXPECT_FLOAT_EQ(back.transmission, 1.0f);
    EXPECT_GT(dot(shadingNormal, VIEW), 0.0f);

    auto const report = DoubleSidedCloth::validateBackFace(
            back, shadingNormal, shadingNormal, VIEW);
    EXPECT_TRUE(report.consistent);

    math::float3 frontNormal;
    Entry const front = DoubleSidedCloth::evaluate(
            Shading::CLOTH, /*capability*/ true, /*enabled*/ true,
            Face::FRONT, /*thickness*/ 1.0f, FRONT_NORMAL, VIEW, frontNormal);
    EXPECT_FALSE(front.flipNormal);
    EXPECT_LT(front.transmission, 1.0f);
    EXPECT_GT(dot(frontNormal, VIEW), 0.0f);
}

// Non-cloth materials are inert in the transmission path even when
// double-sided, matching the shader's SHADING_MODEL_CLOTH guard.
TEST(DoubleSidedClothTest, NonClothMaterialHasNoClothTransmission) {
    math::float3 shadingNormal;
    Entry const entry = DoubleSidedCloth::evaluate(
            Shading::LIT, /*capability*/ true, /*enabled*/ true,
            Face::BACK, /*thickness*/ 0.0f, BACK_NORMAL, VIEW, shadingNormal);
    EXPECT_FLOAT_EQ(entry.transmission, 0.0f);
}

// Back-face consistency validation rejects a normal that points away from the
// viewer, which is precisely the black-back-face defect.
TEST(DoubleSidedClothTest, BackFaceConsistencyRejectsOutwardFacingNormal) {
    Entry entry;
    entry.face = Face::BACK;
    entry.transmission = 0.5f;
    math::float3 const away{0.0f, 0.0f, -1.0f};
    auto const report = DoubleSidedCloth::validateBackFace(
            entry, away, away, VIEW);
    EXPECT_FALSE(report.facesViewer);
    EXPECT_FALSE(report.consistent);

    entry.transmission = 1.5f;
    auto const rangeReport = DoubleSidedCloth::validateBackFace(
            entry, FRONT_NORMAL, FRONT_NORMAL, VIEW);
    EXPECT_FALSE(rangeReport.transmissionInRange);
    EXPECT_FALSE(rangeReport.consistent);
}
