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

#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/LightManager.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/VertexBuffer.h>
#include <filament/View.h>
#include <filament/Viewport.h>

#include <filamat/MaterialBuilder.h>

#include <backend/PixelBufferDescriptor.h>

#include <utils/EntityManager.h>

#include <math/vec2.h>
#include <math/vec3.h>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

using namespace filament;
using namespace filament::math;
using namespace filament::backend;

namespace {

constexpr size_t kThousandMaterials = 1000;
constexpr uint32_t kRenderSize = 64;
// The CPU contract allows one U8 code. The GPU comparison includes framebuffer
// quantization and software rasterization; four 8-bit codes keep the test
// strict without confusing a backend rounding difference with an asset error.
constexpr uint32_t kGpuMaxChannelDifference = 4;

Engine::Backend getTestBackend() noexcept {
    if (char const* const name = std::getenv("FILAMENT_TEST_BACKEND")) {
        if (std::strcmp(name, "opengl") == 0) return Engine::Backend::OPENGL;
        if (std::strcmp(name, "vulkan") == 0) return Engine::Backend::VULKAN;
        if (std::strcmp(name, "metal") == 0) return Engine::Backend::METAL;
        if (std::strcmp(name, "webgpu") == 0) return Engine::Backend::WEBGPU;
    }
    return Engine::Backend::DEFAULT;
}

MaterialParameterEquivalence::PairInput makeLinearR8Pair(
        float constantValue, uint8_t code, uint8_t const* pixels) {
    MaterialParameterEquivalence::PairInput input;
    input.constantValue = constantValue;
    input.pixels = pixels;
    input.pixelByteCount = 1;
    input.width = 1;
    input.height = 1;
    input.x = 0;
    input.y = 0;
    input.componentsPerTexel = 1;
    input.channel = MaterialParameterEquivalence::TextureChannel::RED;
    input.transfer = MaterialParameterEquivalence::TransferFunction::LINEAR;
    return input;
}

} // namespace

TEST(MaterialParameterEquivalenceTest, CanonicalizesBoundaries) {
    bool clamped = false;
    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::canonicalizeUnitScalar(0.0f, &clamped), 0.0f);
    EXPECT_FALSE(clamped);
    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::canonicalizeUnitScalar(1.0f, &clamped), 1.0f);
    EXPECT_FALSE(clamped);

    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::canonicalizeUnitScalar(-0.25f, &clamped), 0.0f);
    EXPECT_TRUE(clamped);
    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::canonicalizeUnitScalar(1.25f, &clamped), 1.0f);
    EXPECT_TRUE(clamped);
    EXPECT_FLOAT_EQ(
            MaterialParameterEquivalence::canonicalizeUnitScalar(
                    std::numeric_limits<float>::quiet_NaN(), &clamped),
            0.0f);
    EXPECT_TRUE(clamped);
    EXPECT_FLOAT_EQ(
            MaterialParameterEquivalence::canonicalizeUnitScalar(
                    std::numeric_limits<float>::infinity(), &clamped),
            0.0f);
    EXPECT_TRUE(clamped);
}

TEST(MaterialParameterEquivalenceTest, QuantizesAndDecodesU8DataMap) {
    EXPECT_EQ(MaterialParameterEquivalence::quantizeUnit8(0.0f), 0);
    EXPECT_EQ(MaterialParameterEquivalence::quantizeUnit8(0.8f), 204);
    EXPECT_EQ(MaterialParameterEquivalence::quantizeUnit8(1.0f), 255);
    EXPECT_EQ(MaterialParameterEquivalence::quantizeUnit8(-1.0f), 0);
    EXPECT_EQ(MaterialParameterEquivalence::quantizeUnit8(2.0f), 255);

    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::decodeUnit8(204,
                    MaterialParameterEquivalence::TransferFunction::LINEAR),
            204.0f / 255.0f);
    EXPECT_FLOAT_EQ(MaterialParameterEquivalence::srgbToLinear(1.0f), 1.0f);
    EXPECT_NEAR(MaterialParameterEquivalence::srgbToLinear(0.5f), 0.21404114f, 1e-6f);
    EXPECT_NEAR(MaterialParameterEquivalence::linearToSrgb(
                    MaterialParameterEquivalence::srgbToLinear(0.8f)),
            0.8f, 1e-5f);
}

TEST(MaterialParameterEquivalenceTest, ThousandConstantAndTextureMaterialsMatch) {
    std::vector<uint8_t> codes(kThousandMaterials);
    std::vector<MaterialParameterEquivalence::PairInput> cases(kThousandMaterials);

    for (size_t i = 0; i < kThousandMaterials; ++i) {
        float const value = static_cast<float>(i) / static_cast<float>(kThousandMaterials - 1);
        codes[i] = MaterialParameterEquivalence::quantizeUnit8(value);
        cases[i] = makeLinearR8Pair(value, codes[i], &codes[i]);
    }

    MaterialParameterEquivalence::BatchReport const report =
            MaterialParameterEquivalence::evaluateBatch(cases.data(), cases.size());

    EXPECT_EQ(report.materialCount, kThousandMaterials);
    EXPECT_EQ(report.equivalentCount, kThousandMaterials);
    EXPECT_EQ(report.mismatchCount, 0u);
    EXPECT_EQ(report.invalidCount, 0u);
    EXPECT_TRUE(report.allEquivalent);
    EXPECT_LE(report.maximumAbsoluteError,
            MaterialParameterEquivalence::DEFAULT_TOLERANCE);
}

TEST(MaterialParameterEquivalenceTest, SupportsBlueChannelInRgba8MetallicMap) {
    uint8_t const metallicCode = 191; // 191 / 255 = 0.7490...
    std::array<uint8_t, 4> const pixels{ 12, 34, metallicCode, 255 };
    float const canonical = MaterialParameterEquivalence::decodeUnit8(
            metallicCode, MaterialParameterEquivalence::TransferFunction::LINEAR);

    MaterialParameterEquivalence::PairInput input;
    input.constantValue = canonical;
    input.pixels = pixels.data();
    input.pixelByteCount = pixels.size();
    input.width = 1;
    input.height = 1;
    input.componentsPerTexel = 4;
    input.channel = MaterialParameterEquivalence::TextureChannel::BLUE;

    MaterialParameterEquivalence::Report const report =
            MaterialParameterEquivalence::comparePair(input);
    EXPECT_TRUE(report.constantFinite);
    EXPECT_TRUE(report.textureValid);
    EXPECT_TRUE(report.equivalent);
    EXPECT_FLOAT_EQ(report.textureValue, canonical);
}

TEST(MaterialParameterEquivalenceTest, RejectsMalformedTextureSourcesWithoutThrowing) {
    MaterialParameterEquivalence::PairInput missingPixels;
    EXPECT_FALSE(MaterialParameterEquivalence::comparePair(missingPixels).equivalent);

    uint8_t pixel = 128;
    MaterialParameterEquivalence::PairInput outOfBounds = makeLinearR8Pair(0.5f, pixel, &pixel);
    outOfBounds.x = 1;
    EXPECT_FALSE(MaterialParameterEquivalence::comparePair(outOfBounds).textureValid);

    MaterialParameterEquivalence::PairInput badChannel = makeLinearR8Pair(0.5f, pixel, &pixel);
    badChannel.channel = MaterialParameterEquivalence::TextureChannel::ALPHA;
    EXPECT_FALSE(MaterialParameterEquivalence::comparePair(badChannel).textureValid);

    std::array<uint8_t, 2> shortRgba{ 0, 0 };
    MaterialParameterEquivalence::PairInput shortBuffer;
    shortBuffer.constantValue = 0.5f;
    shortBuffer.pixels = shortRgba.data();
    shortBuffer.pixelByteCount = shortRgba.size();
    shortBuffer.componentsPerTexel = 4;
    shortBuffer.channel = MaterialParameterEquivalence::TextureChannel::BLUE;
    EXPECT_FALSE(MaterialParameterEquivalence::comparePair(shortBuffer).textureValid);

    MaterialParameterEquivalence::PairInput hugeDimensions = makeLinearR8Pair(0.5f, pixel, &pixel);
    hugeDimensions.width = std::numeric_limits<uint32_t>::max();
    hugeDimensions.height = std::numeric_limits<uint32_t>::max();
    hugeDimensions.componentsPerTexel = 4;
    EXPECT_FALSE(MaterialParameterEquivalence::comparePair(hugeDimensions).textureValid);

    uint8_t validCode = 128;
    MaterialParameterEquivalence::PairInput valid =
            makeLinearR8Pair(128.0f / 255.0f, validCode, &validCode);
    std::array<MaterialParameterEquivalence::PairInput, 2> batch{ valid, missingPixels };
    MaterialParameterEquivalence::BatchReport const report =
            MaterialParameterEquivalence::evaluateBatch(batch.data(), batch.size());
    EXPECT_EQ(report.materialCount, 2u);
    EXPECT_EQ(report.equivalentCount, 1u);
    EXPECT_EQ(report.invalidCount, 1u);
    EXPECT_FALSE(report.allEquivalent);
}

TEST(MaterialParameterEquivalenceTest, GammaEncodedDataMustBeDeclaredAsSrgb) {
    float const linearTarget = 0.8f;
    uint8_t const encodedCode = MaterialParameterEquivalence::quantizeUnit8(
            MaterialParameterEquivalence::linearToSrgb(linearTarget));

    MaterialParameterEquivalence::PairInput treatedAsLinear =
            makeLinearR8Pair(linearTarget, encodedCode, &encodedCode);
    MaterialParameterEquivalence::Report const wrongEncoding =
            MaterialParameterEquivalence::comparePair(treatedAsLinear);
    EXPECT_FALSE(wrongEncoding.equivalent);
    EXPECT_GT(wrongEncoding.absoluteError, 0.05f);

    MaterialParameterEquivalence::PairInput declaredSrgb = treatedAsLinear;
    declaredSrgb.transfer = MaterialParameterEquivalence::TransferFunction::SRGB;
    MaterialParameterEquivalence::Report const correctEncoding =
            MaterialParameterEquivalence::comparePair(declaredSrgb);
    EXPECT_TRUE(correctEncoding.equivalent);
    EXPECT_LE(correctEncoding.absoluteError,
            MaterialParameterEquivalence::DEFAULT_TOLERANCE * 2.0f);
}

class MaterialParameterRenderingTest : public testing::Test {
protected:
    static constexpr float kQuadVertices[4][3] = {
            { -1.0f, -1.0f, 0.0f },
            { 1.0f, -1.0f, 0.0f },
            { -1.0f, 1.0f, 0.0f },
            { 1.0f, 1.0f, 0.0f },
    };
    static constexpr float kQuadUvs[4][2] = {
            { 0.0f, 0.0f },
            { 1.0f, 0.0f },
            { 0.0f, 1.0f },
            { 1.0f, 1.0f },
    };
    static constexpr float kQuadTangents[4][4] = {
            { 0.0f, 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 0.0f, 1.0f },
    };
    static constexpr uint16_t kQuadIndices[6] = { 0, 1, 2, 2, 1, 3 };

    void SetUp() override {
        mEngine = Engine::Builder().backend(getTestBackend()).build();
        if (mEngine == nullptr) {
            GTEST_SKIP() << "No rendering backend is available";
        }

        mSwapChain = mEngine->createSwapChain(kRenderSize, kRenderSize);
        mRenderer = mEngine->createRenderer();
        mScene = mEngine->createScene();

        mCameraEntity = utils::EntityManager::get().create();
        mCamera = mEngine->createCamera(mCameraEntity);
        mCamera->setProjection(Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, 0.1, 10.0);
        mCamera->lookAt(double3{ 0.0, 0.0, 4.0 }, double3{ 0.0, 0.0, 0.0 },
                double3{ 0.0, 1.0, 0.0 });

        mView = mEngine->createView();
        mView->setViewport({ 0, 0, kRenderSize, kRenderSize });
        mView->setScene(mScene);
        mView->setCamera(mCamera);
        mView->setPostProcessingEnabled(false);
        mView->setDithering(View::Dithering::NONE);
        mView->setAntiAliasing(View::AntiAliasing::NONE);
        mView->setShadowingEnabled(false);

        mVertexBuffer = VertexBuffer::Builder()
                               .vertexCount(4)
                               .bufferCount(3)
                               .attribute(VertexAttribute::POSITION, 0,
                                       VertexBuffer::AttributeType::FLOAT3)
                               .attribute(VertexAttribute::UV0, 1,
                                       VertexBuffer::AttributeType::FLOAT2)
                               .attribute(VertexAttribute::TANGENTS, 2,
                                       VertexBuffer::AttributeType::FLOAT4)
                               .build(*mEngine);
        mVertexBuffer->setBufferAt(*mEngine, 0,
                VertexBuffer::BufferDescriptor(kQuadVertices, sizeof(kQuadVertices)));
        mVertexBuffer->setBufferAt(*mEngine, 1,
                VertexBuffer::BufferDescriptor(kQuadUvs, sizeof(kQuadUvs)));
        mVertexBuffer->setBufferAt(*mEngine, 2,
                VertexBuffer::BufferDescriptor(kQuadTangents, sizeof(kQuadTangents)));

        mIndexBuffer = IndexBuffer::Builder()
                               .indexCount(6)
                               .bufferType(IndexBuffer::IndexType::USHORT)
                               .build(*mEngine);
        mIndexBuffer->setBuffer(*mEngine,
                IndexBuffer::BufferDescriptor(kQuadIndices, sizeof(kQuadIndices)));

        mConstantMaterial = buildMaterial(/*textured=*/false);
        mTextureMaterial = buildMaterial(/*textured=*/true);
        ASSERT_NE(mConstantMaterial, nullptr);
        ASSERT_NE(mTextureMaterial, nullptr);
        mConstantInstance = mConstantMaterial->createInstance();
        mTextureInstance = mTextureMaterial->createInstance();

        mQuadEntity = utils::EntityManager::get().create();
        RenderableManager::Builder(1)
                .boundingBox({ { -1.0f, -1.0f, -0.1f }, { 1.0f, 1.0f, 0.1f } })
                .geometry(0, RenderableManager::PrimitiveType::TRIANGLES,
                        mVertexBuffer, mIndexBuffer, 0, 6)
                .material(0, mConstantInstance)
                .culling(false)
                .castShadows(false)
                .receiveShadows(false)
                .build(*mEngine, mQuadEntity);
        mScene->addEntity(mQuadEntity);

        mLightEntity = utils::EntityManager::get().create();
        LightManager::Builder(LightManager::Type::DIRECTIONAL)
                .intensity(110000.0f)
                .direction({ 0.0f, 0.0f, -1.0f })
                .castShadows(false)
                .build(*mEngine, mLightEntity);
        mScene->addEntity(mLightEntity);
    }

    void TearDown() override {
        if (mEngine == nullptr) {
            return;
        }
        // Remove the renderable before destroying its material instances; the
        // engine asserts when a destroyed instance is still bound to an entity.
        if (mQuadEntity) {
            mEngine->destroy(mQuadEntity);
            utils::EntityManager::get().destroy(mQuadEntity);
        }
        if (mLightEntity) {
            mEngine->destroy(mLightEntity);
            utils::EntityManager::get().destroy(mLightEntity);
        }

        for (Texture* texture : mTextures) {
            mEngine->destroy(texture);
        }
        mEngine->destroy(mTextureInstance);
        mEngine->destroy(mConstantInstance);
        mEngine->destroy(mTextureMaterial);
        mEngine->destroy(mConstantMaterial);
        mEngine->destroy(mIndexBuffer);
        mEngine->destroy(mVertexBuffer);
        mEngine->destroy(mView);
        mEngine->destroy(mScene);
        mEngine->destroyCameraComponent(mCameraEntity);
        utils::EntityManager::get().destroy(mCameraEntity);
        mEngine->destroy(mRenderer);
        mEngine->destroy(mSwapChain);
        Engine::destroy(&mEngine);
    }

    Material* buildMaterial(bool const textured) {
        constexpr char const* kConstantFragment = R"(
            void material(inout MaterialInputs material) {
                prepareMaterial(material);
                material.baseColor = vec4(0.80, 0.20, 0.10, 1.0);
                material.roughness = 0.55;
                material.metallic = materialParams.metallicValue;
            }
        )";
        constexpr char const* kTextureFragment = R"(
            void material(inout MaterialInputs material) {
                prepareMaterial(material);
                material.baseColor = vec4(0.80, 0.20, 0.10, 1.0);
                material.roughness = 0.55;
                material.metallic = texture(materialParams_metallicMap, getUV0()).r;
            }
        )";

        filamat::MaterialBuilder builder;
        builder.init();
        builder.name(textured ? "MetallicSourceTextureEquivalence"
                              : "MetallicSourceConstantEquivalence");
        builder.shading(Shading::LIT);
        builder.targetApi(filamat::targetApiFromBackend(mEngine->getBackend()));
        builder.platform(filamat::MaterialBuilder::Platform::DESKTOP);
        builder.optimization(filamat::MaterialBuilder::Optimization::NONE);
        builder.require(VertexAttribute::UV0);
        if (textured) {
            builder.parameter("metallicMap",
                    filamat::MaterialBuilder::SamplerType::SAMPLER_2D,
                    filamat::MaterialBuilder::SamplerFormat::FLOAT);
        } else {
            builder.parameter("metallicValue",
                    filamat::MaterialBuilder::UniformType::FLOAT);
        }
        builder.material(textured ? kTextureFragment : kConstantFragment);

        filamat::Package const package = builder.build(mEngine->getJobSystem());
        if (!package.isValid()) {
            ADD_FAILURE() << "Failed to compile metallic equivalence material";
            return nullptr;
        }
        return Material::Builder().package(package.getData(), package.getSize()).build(*mEngine);
    }

    std::vector<uint8_t> renderCurrentMaterial() {
        RenderableManager& renderableManager = mEngine->getRenderableManager();
        RenderableManager::Instance const renderable =
                renderableManager.getInstance(mQuadEntity);
        renderableManager.setMaterialInstanceAt(renderable, 0,
                mCurrentInstance);

        std::vector<uint8_t> pixels(kRenderSize * kRenderSize * 4, 0);
        bool readbackReady = false;
        PixelBufferDescriptor descriptor(pixels.data(), pixels.size(),
                PixelDataFormat::RGBA, PixelDataType::UBYTE,
                [](void*, size_t, void* user) {
                    *static_cast<bool*>(user) = true;
                },
                &readbackReady);

        EXPECT_TRUE(mRenderer->beginFrame(mSwapChain));
        mRenderer->render(mView);
        mRenderer->readPixels(0, 0, kRenderSize, kRenderSize, std::move(descriptor));
        mRenderer->endFrame();
        mEngine->flushAndWait();
        EXPECT_TRUE(readbackReady);
        return pixels;
    }

    static uint32_t maximumChannelDifference(
            std::vector<uint8_t> const& lhs, std::vector<uint8_t> const& rhs) {
        uint32_t maximum = 0;
        for (size_t i = 0; i + 3 < lhs.size(); i += 4) {
            for (size_t channel = 0; channel < 3; ++channel) {
                uint32_t const difference =
                        std::abs(static_cast<int>(lhs[i + channel]) -
                                 static_cast<int>(rhs[i + channel]));
                maximum = std::max(maximum, difference);
            }
        }
        return maximum;
    }

    static double meanLuma(std::vector<uint8_t> const& pixels) {
        double sum = 0.0;
        size_t count = 0;
        for (size_t i = 0; i + 2 < pixels.size(); i += 4) {
            sum += 0.2126 * pixels[i] + 0.7152 * pixels[i + 1] + 0.0722 * pixels[i + 2];
            ++count;
        }
        return sum / static_cast<double>(count);
    }

    Engine* mEngine = nullptr;
    SwapChain* mSwapChain = nullptr;
    Renderer* mRenderer = nullptr;
    Scene* mScene = nullptr;
    View* mView = nullptr;
    Camera* mCamera = nullptr;
    utils::Entity mCameraEntity;
    VertexBuffer* mVertexBuffer = nullptr;
    IndexBuffer* mIndexBuffer = nullptr;
    Material* mConstantMaterial = nullptr;
    Material* mTextureMaterial = nullptr;
    MaterialInstance* mConstantInstance = nullptr;
    MaterialInstance* mTextureInstance = nullptr;
    MaterialInstance* mCurrentInstance = nullptr;
    utils::Entity mQuadEntity;
    utils::Entity mLightEntity;
    std::vector<Texture*> mTextures;
};

TEST_F(MaterialParameterRenderingTest, ConstantAndTextureMetallicRenderWithinTolerance) {
    std::array<float, 5> const values{ 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
    std::vector<double> constantLuma;
    constantLuma.reserve(values.size());

    for (float const requested : values) {
        uint8_t const code = MaterialParameterEquivalence::quantizeUnit8(requested);
        float const canonical = MaterialParameterEquivalence::decodeUnit8(
                code, MaterialParameterEquivalence::TransferFunction::LINEAR);

        mConstantInstance->setParameter("metallicValue", canonical);

        auto* texture = Texture::Builder()
                                .width(1)
                                .height(1)
                                .levels(1)
                                .sampler(Texture::Sampler::SAMPLER_2D)
                                .format(Texture::InternalFormat::R8)
                                .usage(Texture::Usage::UPLOADABLE | Texture::Usage::SAMPLEABLE)
                                .build(*mEngine);
        ASSERT_NE(texture, nullptr);
        mTextures.push_back(texture);

        Texture::PixelBufferDescriptor descriptor(&code, sizeof(code),
                Texture::Format::R, Texture::Type::UBYTE);
        texture->setImage(*mEngine, 0, std::move(descriptor));
        TextureSampler const sampler(TextureSampler::MinFilter::NEAREST,
                TextureSampler::MagFilter::NEAREST);
        mTextureInstance->setParameter("metallicMap", texture, sampler);
        mEngine->flushAndWait();

        mCurrentInstance = mConstantInstance;
        std::vector<uint8_t> const constantPixels = renderCurrentMaterial();
        mCurrentInstance = mTextureInstance;
        std::vector<uint8_t> const texturePixels = renderCurrentMaterial();

        uint32_t const maxDifference =
                maximumChannelDifference(constantPixels, texturePixels);
        double const constantMeanLuma = meanLuma(constantPixels);
        double const textureMeanLuma = meanLuma(texturePixels);
        constantLuma.push_back(constantMeanLuma);

        std::printf("[MaterialParameterEquivalence] value=%.2f code=%u canonical=%.6f "
                    "maxChannelDiff=%u constantLuma=%.3f textureLuma=%.3f\n",
                requested, static_cast<unsigned>(code), canonical, maxDifference,
                constantMeanLuma, textureMeanLuma);
        EXPECT_LE(maxDifference, kGpuMaxChannelDifference);
        EXPECT_NEAR(constantMeanLuma, textureMeanLuma, 2.0);
    }

    // The scene must actually respond to metallic; otherwise the equality check
    // could pass on two black or otherwise invariant images.
    EXPECT_GT(constantLuma.back(), constantLuma.front() + 1.0);
}
