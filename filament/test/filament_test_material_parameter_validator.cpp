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

#include "MaterialParameterValidator.h"
#include "UniformBuffer.h"

#include "details/Engine.h"
#include "details/Material.h"
#include "details/MaterialInstance.h"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>

#include <filamat/MaterialBuilder.h>

#include <math/mat3.h>
#include <math/vec4.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace filament;
using namespace filament::math;

namespace {

using Validator = MaterialParameterValidator;
using Status = Validator::Status;
using ValueType = Validator::ValueType;
using Rule = Validator::Rule;
using Value = Validator::Value;

Rule makeRule(std::string_view const name, ValueType const type,
        double const min = -std::numeric_limits<double>::infinity(),
        double const max = std::numeric_limits<double>::infinity(),
        uint16_t const elementCount = 1) {
    Rule rule{};
    rule.expectedType = type;
    rule.componentCount = static_cast<uint8_t>(Validator::componentsPerValue(type));
    rule.elementCount = elementCount;
    rule.range = { min, max };
    size_t const length = std::min<size_t>(name.size(), Validator::MAX_NAME_LENGTH);
    std::memcpy(rule.name, name.data(), length);
    rule.nameLength = static_cast<uint16_t>(length);
    return rule;
}

Value scalarValue(ValueType const type, void const* data) {
    size_t const size = Validator::componentsPerValue(type) * Validator::componentSize(type);
    return { type, data, 1, size };
}

Material* buildValidationMaterial(Engine* engine) {
    std::string shaderCode(R"(
        void material(inout MaterialInputs material) {
            prepareMaterial(material);
            material.baseColor = vec4(1.0);
        }
    )");

    filamat::MaterialBuilder builder;
    builder.init();
    builder.name("ParameterValidatorMaterial");
    builder.material(shaderCode.c_str());
    builder.parameter("roughness", filamat::MaterialBuilder::UniformType::FLOAT);
    builder.parameter("metalness", filamat::MaterialBuilder::UniformType::FLOAT);
    builder.parameter("color", filamat::MaterialBuilder::UniformType::FLOAT4);
    builder.parameter("count", filamat::MaterialBuilder::UniformType::INT);
    builder.parameter("direction", filamat::MaterialBuilder::UniformType::FLOAT3);

    filamat::Package package = builder.build(engine->getJobSystem());
    EXPECT_TRUE(package.isValid());
    return Material::Builder().package(package.getData(), package.getSize()).build(*engine);
}

} // anonymous namespace

TEST(MaterialParameterValidator, AcceptsValidValuesAndBoundaries) {
    Rule rule = makeRule("roughness", ValueType::Float, 0.0, 1.0);
    Validator validator(&rule, 1);
    ASSERT_EQ(validator.size(), 1u);

    for (float const value : { 0.0f, 0.25f, 0.5f, 1.0f }) {
        Value view = scalarValue(ValueType::Float, &value);
        Validator::Report report = validator.validate("roughness", view);
        EXPECT_TRUE(report.accepted()) << Validator::toString(report.status);
        EXPECT_EQ(report.status, Status::Accepted);
    }
}

TEST(MaterialParameterValidator, ClassifiesOutOfRangeValues) {
    Rule rule = makeRule("roughness", ValueType::Float, 0.0, 1.0);
    Validator validator(&rule, 1);

    float const below = -0.0001f;
    Value belowView = scalarValue(ValueType::Float, &below);
    Validator::Report belowReport = validator.validate("roughness", belowView);
    EXPECT_EQ(belowReport.status, Status::OutOfRange);
    EXPECT_EQ(belowReport.elementIndex, 0u);
    EXPECT_EQ(belowReport.componentIndex, 0u);
    EXPECT_LT(belowReport.observed, 0.0);

    float const above = 1.0001f;
    Value aboveView = scalarValue(ValueType::Float, &above);
    Validator::Report aboveReport = validator.validate(0, aboveView);
    EXPECT_EQ(aboveReport.status, Status::OutOfRange);
    EXPECT_GT(aboveReport.observed, 1.0);
}

TEST(MaterialParameterValidator, ClassifiesMissingParameterAndMissingValue) {
    Rule rule = makeRule("present", ValueType::Float);
    Validator validator(&rule, 1);
    float value = 1.0f;
    Value view = scalarValue(ValueType::Float, &value);

    Validator::Report missingName = validator.validate("absent", view);
    EXPECT_EQ(missingName.status, Status::MissingParameter);

    Value nullView{ ValueType::Float, nullptr, 1, sizeof(float) };
    Validator::Report missingValue = validator.validate("present", nullView);
    EXPECT_EQ(missingValue.status, Status::MissingValue);

    Validator::Report emptyName = validator.validate(std::string_view{}, view);
    EXPECT_EQ(emptyName.status, Status::MissingParameter);
    EXPECT_GE(validator.rejectedCount(), 3u);
}

TEST(MaterialParameterValidator, ClassifiesTypeMismatch) {
    Rule floatRule = makeRule("floatParam", ValueType::Float);
    Validator floatValidator(&floatRule, 1);
    int32_t integer = 7;
    Value intView = scalarValue(ValueType::Int, &integer);
    EXPECT_EQ(floatValidator.validate("floatParam", intView).status, Status::TypeMismatch);

    Rule intRule = makeRule("intParam", ValueType::Int);
    Validator intValidator(&intRule, 1);
    float floating = 1.0f;
    Value floatView = scalarValue(ValueType::Float, &floating);
    EXPECT_EQ(intValidator.validate("intParam", floatView).status, Status::TypeMismatch);

    Rule vec4Rule = makeRule("vec4Param", ValueType::Float4);
    Validator vec4Validator(&vec4Rule, 1);
    float3 vec3{ 1.0f, 2.0f, 3.0f };
    Value vec3View{ ValueType::Float3, &vec3, 1, sizeof(vec3) };
    EXPECT_EQ(vec4Validator.validate("vec4Param", vec3View).status, Status::TypeMismatch);

    Rule mat3Rule = makeRule("mat3Param", ValueType::Mat3);
    Validator mat3Validator(&mat3Rule, 1);
    mat4f matrix4{};
    Value mat4View{ ValueType::Mat4, &matrix4, 1, sizeof(matrix4) };
    EXPECT_EQ(mat3Validator.validate("mat3Param", mat4View).status, Status::TypeMismatch);
}

TEST(MaterialParameterValidator, RejectsNaNAndInfinityWithoutCrashing) {
    Rule rule = makeRule("finiteOnly", ValueType::Float, -1.0, 1.0);
    Validator validator(&rule, 1);

    for (float const value : { std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity() }) {
        Value view = scalarValue(ValueType::Float, const_cast<float*>(&value));
        Validator::Report report = validator.validate("finiteOnly", view);
        EXPECT_EQ(report.status, Status::NonFiniteValue);
    }

    float4 vectorValue{ 0.1f, std::numeric_limits<float>::quiet_NaN(), 0.3f,
            std::numeric_limits<float>::infinity() };
    Rule vectorRule = makeRule("vector", ValueType::Float4, -10.0, 10.0);
    Validator vectorValidator(&vectorRule, 1);
    Value vectorView{ ValueType::Float4, &vectorValue, 1, sizeof(vectorValue) };
    Validator::Report report = vectorValidator.validate("vector", vectorView);
    EXPECT_EQ(report.status, Status::NonFiniteValue);
    EXPECT_EQ(report.componentIndex, 1u);
}

TEST(MaterialParameterValidator, RejectsTamperedRulesAndRespectsHardCapacity) {
    static_assert(Validator::MAX_RULES * sizeof(Rule) <= 128u * 1024u,
            "validation table memory budget exceeded");
    EXPECT_EQ(Validator::MAX_RULES * sizeof(Rule), 128u * 1024u);

    Rule rule = makeRule("tampered", ValueType::Float, 0.0, 1.0);
    Validator validator(&rule, 1);
    float value = 0.5f;
    Value view = scalarValue(ValueType::Float, &value);
    ASSERT_TRUE(validator.validate("tampered", view).accepted());

    Rule& stored = const_cast<Rule&>(validator.rule(0));
    stored.range.max = std::numeric_limits<double>::quiet_NaN();
    Validator::Report tamperedRange = validator.validate(0, view);
    EXPECT_EQ(tamperedRange.status, Status::InvalidTable);

    Rule secondRule = makeRule("tampered-type", ValueType::Float);
    Validator secondValidator(&secondRule, 1);
    Rule& secondStored = const_cast<Rule&>(secondValidator.rule(0));
    secondStored.expectedType = static_cast<ValueType>(250);
    EXPECT_EQ(secondValidator.validate(0, view).status, Status::InvalidTable);
    EXPECT_GE(secondValidator.rejectedCount(), 1u);

    Rule malformed{};
    malformed.nameLength = Validator::MAX_NAME_LENGTH + 1;
    Validator malformedValidator(&malformed, 1);
    EXPECT_EQ(malformedValidator.size(), 0u);
    EXPECT_EQ(malformedValidator.validate("anything", view).status,
            Status::MissingParameter);

    std::vector<Rule> manyRules;
    manyRules.reserve(Validator::MAX_RULES + 5);
    for (size_t i = 0; i < Validator::MAX_RULES + 5; ++i) {
        Rule many = makeRule("placeholder", ValueType::Float);
        std::string name = "parameter_" + std::to_string(i);
        ASSERT_LE(name.size(), Validator::MAX_NAME_LENGTH);
        std::memcpy(many.name, name.data(), name.size());
        many.nameLength = static_cast<uint16_t>(name.size());
        manyRules.push_back(many);
    }
    Validator cappedValidator(manyRules.data(), manyRules.size());
    EXPECT_EQ(cappedValidator.size(), Validator::MAX_RULES);
    EXPECT_TRUE(cappedValidator.isCapacityExceeded());
    EXPECT_EQ(cappedValidator.addRule(makeRule("one-more", ValueType::Float)),
            Status::TableFull);
    EXPECT_EQ(cappedValidator.size(), Validator::MAX_RULES);
}

TEST(MaterialParameterValidator, MaterialInstanceRejectsInvalidWritesAtomically) {
    Engine* engine = Engine::create(Engine::Backend::NOOP);
    ASSERT_NE(engine, nullptr);

    Material* material = buildValidationMaterial(engine);
    ASSERT_NE(material, nullptr);
    MaterialInstance* instance = material->createInstance();
    ASSERT_NE(instance, nullptr);
    FMaterialInstance* fInstance = downcast(instance);

    instance->setParameter("roughness", 0.5f);
    EXPECT_FLOAT_EQ(instance->getParameter<float>("roughness"), 0.5f);

    int32_t wrongType = 1;
    instance->setParameter("roughness", wrongType);
    EXPECT_FLOAT_EQ(instance->getParameter<float>("roughness"), 0.5f);

    instance->setParameter("roughness", std::numeric_limits<float>::quiet_NaN());
    EXPECT_TRUE(std::isfinite(instance->getParameter<float>("roughness")));
    EXPECT_FLOAT_EQ(instance->getParameter<float>("roughness"), 0.5f);

    instance->setParameter("roughness", std::numeric_limits<float>::infinity());
    EXPECT_FLOAT_EQ(instance->getParameter<float>("roughness"), 0.5f);

    float4 color{ 0.1f, 0.2f, 0.3f, 1.0f };
    instance->setParameter("color", color);
    EXPECT_EQ(instance->getParameter<float4>("color"), color);

    float3 wrongVector{ 1.0f, 2.0f, 3.0f };
    instance->setParameter("color", wrongVector);
    EXPECT_EQ(instance->getParameter<float4>("color"), color);

    instance->setParameter("count", 7);
    EXPECT_EQ(instance->getParameter<int32_t>("count"), 7);
    instance->setParameter("count", 1.5f);
    EXPECT_EQ(instance->getParameter<int32_t>("count"), 7);

    EXPECT_NO_THROW(instance->setParameter("missing_parameter", 1.0f));
    EXPECT_GT(fInstance->getMaterial()->getParameterValidator().rejectedCount(), 0u);

    engine->destroy(instance);
    engine->destroy(material);
    Engine::destroy(engine);
}

TEST(MaterialParameterValidator, ConcurrentWritesDoNotTearValues) {
    Engine* engine = Engine::create(Engine::Backend::NOOP);
    ASSERT_NE(engine, nullptr);

    Material* material = buildValidationMaterial(engine);
    ASSERT_NE(material, nullptr);
    MaterialInstance* instance = material->createInstance();
    ASSERT_NE(instance, nullptr);

    constexpr int kWriterCount = 8;
    constexpr int kReaderCount = 4;
    constexpr int kIterations = 2000;
    std::atomic<bool> start{ false };
    std::vector<std::thread> writers;
    std::vector<std::thread> readers;

    for (int thread = 0; thread < kWriterCount; ++thread) {
        writers.emplace_back([&, thread]() {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int iteration = 0; iteration < kIterations; ++iteration) {
                float const value = static_cast<float>((thread * kIterations + iteration) % 1000)
                        / 1000.0f;
                instance->setParameter("roughness", value);
                float4 const color{ value, value, value, 1.0f };
                instance->setParameter("color", color);

                if (iteration % 257 == 0) {
                    instance->setParameter("roughness",
                            std::numeric_limits<float>::quiet_NaN());
                    instance->setParameter("color", float4{ 0.0f, 0.0f, 0.0f, 0.0f });
                }
            }
        });
    }

    std::atomic<bool> stopReaders{ false };
    for (int thread = 0; thread < kReaderCount; ++thread) {
        readers.emplace_back([&]() {
            while (!stopReaders.load(std::memory_order_relaxed)) {
                float const roughness = instance->getParameter<float>("roughness");
                float4 const color = instance->getParameter<float4>("color");
                EXPECT_TRUE(std::isfinite(roughness));
                EXPECT_GE(roughness, 0.0f);
                EXPECT_LT(roughness, 1.0f);
                EXPECT_EQ(color.x, color.y);
                EXPECT_EQ(color.y, color.z);
            }
        });
    }

    start.store(true, std::memory_order_release);
    for (std::thread& writer : writers) {
        writer.join();
    }
    stopReaders.store(true, std::memory_order_release);
    for (std::thread& reader : readers) {
        reader.join();
    }

    float const finalRoughness = instance->getParameter<float>("roughness");
    float4 const finalColor = instance->getParameter<float4>("color");
    EXPECT_TRUE(std::isfinite(finalRoughness));
    EXPECT_GE(finalRoughness, 0.0f);
    EXPECT_LT(finalRoughness, 1.0f);
    EXPECT_EQ(finalColor.x, finalColor.y);
    EXPECT_EQ(finalColor.y, finalColor.z);
    EXPECT_FLOAT_EQ(finalColor.w, 1.0f);

    engine->destroy(instance);
    engine->destroy(material);
    Engine::destroy(engine);
}

TEST(MaterialParameterValidator, ValidationHotPathMeasurement) {
    // Timing is environment- and optimization-level dependent. This smoke test keeps the hot
    // path exercised and reports the local ratio; the component uses O(1) field lookup and
    // scans only the supplied components.
    BufferInterfaceBlock::Builder builder;
    builder.name("MaterialParams");
    builder.add({ { "roughness", 0, backend::UniformType::FLOAT } });
    BufferInterfaceBlock block = builder.build();
    MaterialParameterValidator validator(block);
    BufferInterfaceBlock::FieldInfo const* info = block.getFieldInfo("roughness");

    UniformBuffer uniforms(16);
    float value = 0.42f;
    Value view = scalarValue(ValueType::Float, &value);
    constexpr size_t kIterations = 1'000'000;
    float checksum = 0.0f;

    auto baselineStart = std::chrono::steady_clock::now();
    for (size_t i = 0; i < kIterations; ++i) {
        value = 0.42f + static_cast<float>(i & 7) * 0.001f;
        uniforms.setUniformUntyped<4>(info->getBufferOffset(), &value);
        checksum += value;
    }
    auto baselineEnd = std::chrono::steady_clock::now();

    auto validatedStart = std::chrono::steady_clock::now();
    for (size_t i = 0; i < kIterations; ++i) {
        value = 0.42f + static_cast<float>(i & 7) * 0.001f;
        view.data = &value;
        Validator::Report report = validator.validateField(*info, view);
        ASSERT_TRUE(report.accepted());
        uniforms.setUniformUntyped<4>(info->getBufferOffset(), &value);
        checksum += uniforms.getUniform<float>(info->getBufferOffset());
    }
    auto validatedEnd = std::chrono::steady_clock::now();

    double const baselineNs =
            std::chrono::duration<double, std::nano>(baselineEnd - baselineStart).count()
            / static_cast<double>(kIterations);
    double const validatedNs =
            std::chrono::duration<double, std::nano>(validatedEnd - validatedStart).count()
            / static_cast<double>(kIterations);
    double const ratio = validatedNs / baselineNs;
    std::printf(
            "MaterialParameterValidator overhead: baseline=%.2f ns validated=%.2f "
            "ns ratio=%.4f\n",
            baselineNs, validatedNs, ratio);
    EXPECT_GT(checksum, 0.0f);
}
