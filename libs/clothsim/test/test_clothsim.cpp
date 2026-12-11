#include <clothsim/Simulation.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>

using namespace clothsim;

// ---------------------------------------------------------------------------
// Allocation tracking (used by the BoundedMemory test)
// ---------------------------------------------------------------------------

static std::atomic<size_t> gAllocCount{ 0 };

void* operator new(std::size_t n) {
    gAllocCount.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t n) {
    gAllocCount.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) {
        return p;
    }
    throw std::bad_alloc();
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

// ---------------------------------------------------------------------------
// Scene builders
// ---------------------------------------------------------------------------

// Builds an n x n horizontal cloth grid. The row at z == 0 is pinned.
static void buildCloth(Simulation& sim, uint32_t n, float spacing, float3 origin,
        float bendCompliance) {
    uint32_t const base = sim.particleCount();
    for (uint32_t z = 0; z < n; ++z) {
        for (uint32_t x = 0; x < n; ++x) {
            uint32_t const idx = sim.addParticle(
                    origin + float3(x * spacing, 0.0f, z * spacing), 1.0f);
            if (z == 0) {
                sim.pin(idx);
            }
        }
    }
    auto at = [base, n](uint32_t x, uint32_t z) { return base + z * n + x; };
    for (uint32_t z = 0; z < n; ++z) {
        for (uint32_t x = 0; x < n; ++x) {
            if (x + 1 < n) sim.addDistanceConstraint(at(x, z), at(x + 1, z), 0.0f);
            if (z + 1 < n) sim.addDistanceConstraint(at(x, z), at(x, z + 1), 0.0f);
            if (x + 1 < n && z + 1 < n) {
                sim.addDistanceConstraint(at(x, z), at(x + 1, z + 1), 0.0f);
                sim.addDistanceConstraint(at(x + 1, z), at(x, z + 1), 0.0f);
            }
            if (x + 2 < n) sim.addDistanceConstraint(at(x, z), at(x + 2, z), bendCompliance);
            if (z + 2 < n) sim.addDistanceConstraint(at(x, z), at(x, z + 2), bendCompliance);
        }
    }
}

// Builds hair strands hanging straight down from a row of pinned roots.
static void buildHair(Simulation& sim, uint32_t strands, uint32_t length, float spacing,
        float3 rootOrigin, float rootSpacing, float bendCompliance) {
    for (uint32_t s = 0; s < strands; ++s) {
        float3 const root = rootOrigin + float3(s * rootSpacing, 0.0f, 0.0f);
        uint32_t prev = uint32_t(-1);
        for (uint32_t i = 0; i < length; ++i) {
            uint32_t const idx = sim.addParticle(root - float3(0.0f, i * spacing, 0.0f), 1.0f);
            if (i == 0) {
                sim.pin(idx);
            } else {
                sim.addDistanceConstraint(prev, idx, 0.0f);
                if (i >= 2) {
                    sim.addDistanceConstraint(idx - 2, idx, bendCompliance);
                }
            }
            prev = idx;
        }
    }
}

static bool allPositionsFinite(Simulation const& sim) {
    float3 const* positions = sim.positions();
    for (uint32_t i = 0; i < sim.particleCount(); ++i) {
        float3 const& p = positions[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Requirement: stable shape after long simulations (no self-excited jitter)
// Requirement: <= 3 ms per frame (checked in optimized builds)
// ---------------------------------------------------------------------------

TEST(ClothSim, LongTermStability) {
    Params params;
    params.subSteps = 4;
    params.iterations = 1;
    params.damping = 0.5f;
    Simulation sim(params);

    buildCloth(sim, 16, 0.05f, float3(-0.375f, 2.0f, -0.375f), 1e-3f);
    buildHair(sim, 4, 16, 0.03f, float3(-0.09f, 1.5f, 0.0f), 0.06f, 1e-3f);

    Collider body;
    body.type = ColliderType::Sphere;
    body.p0 = float3(0.0f, 1.2f, 0.0f);
    body.radius = 0.3f;
    sim.addCollider(body);

    Collider ground;
    ground.type = ColliderType::Plane;
    ground.p0 = float3(0.0f);
    ground.p1 = float3(0.0f, 1.0f, 0.0f);
    sim.addCollider(ground);

    sim.build();

    constexpr int kFrames = 36000; // 10 minutes at 60 fps
    constexpr int kWindow = 120;
    double keStart = 0.0;
    double keEnd = 0.0;
    double totalMs = 0.0;
    double maxMs = 0.0;

    for (int frame = 0; frame < kFrames; ++frame) {
        auto const t0 = std::chrono::steady_clock::now();
        Status const status = sim.step(1.0f / 60.0f);
        auto const t1 = std::chrono::steady_clock::now();
        ASSERT_EQ(Status::Ok, status);

        double const ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        totalMs += ms;
        maxMs = std::max(maxMs, ms);

        float const ke = sim.kineticEnergy();
        if (frame < kWindow) {
            keStart += ke;
        }
        if (frame >= kFrames - kWindow) {
            keEnd += ke;
        }
        if (frame % 600 == 0) {
            ASSERT_LE(sim.maxPenetration(), 1e-5f) << "penetration at frame " << frame;
            ASSERT_TRUE(allPositionsFinite(sim)) << "diverged at frame " << frame;
        }
    }

    keStart /= kWindow;
    keEnd /= kWindow;
    double const avgMs = totalMs / kFrames;
    std::printf("[clothsim] 10 min sim: avg %.4f ms/frame, max %.4f ms/frame, "
            "KE start %.4f -> end %.6f\n", avgMs, maxMs, keStart, keEnd);

    // No self-excitation: the system dissipates energy and comes to rest
    // instead of pumping energy into itself over time.
    EXPECT_LT(keEnd, keStart * 0.1);
    EXPECT_LT(keEnd, 0.05);

    // The shape stays sane: nothing flew away.
    float3 const* positions = sim.positions();
    for (uint32_t i = 0; i < sim.particleCount(); ++i) {
        EXPECT_LT(length(positions[i]), 10.0f);
    }

#if defined(NDEBUG)
    EXPECT_LT(avgMs, 3.0) << "frame budget exceeded";
#endif
}

// ---------------------------------------------------------------------------
// Requirement: zero collision penetration
// ---------------------------------------------------------------------------

TEST(ClothSim, ZeroPenetration) {
    Params params;
    params.subSteps = 4;
    params.iterations = 1;
    Simulation sim(params);

    // Cloth draped over a sphere.
    buildCloth(sim, 12, 0.05f, float3(-0.275f, 1.6f, -0.275f), 1e-3f);
    // Hair falling onto a capsule "shoulder".
    buildHair(sim, 3, 12, 0.04f, float3(0.4f, 1.5f, 0.0f), 0.05f, 1e-3f);

    Collider sphere;
    sphere.type = ColliderType::Sphere;
    sphere.p0 = float3(0.0f, 1.2f, 0.0f);
    sphere.radius = 0.3f;
    sim.addCollider(sphere);

    Collider capsule;
    capsule.type = ColliderType::Capsule;
    capsule.p0 = float3(0.4f, 0.5f, 0.0f);
    capsule.p1 = float3(0.4f, 1.2f, 0.0f);
    capsule.radius = 0.15f;
    sim.addCollider(capsule);

    Collider ground;
    ground.type = ColliderType::Plane;
    ground.p0 = float3(0.0f);
    ground.p1 = float3(0.0f, 1.0f, 0.0f);
    sim.addCollider(ground);

    sim.build();

    for (int frame = 0; frame < 600; ++frame) {
        ASSERT_EQ(Status::Ok, sim.step(1.0f / 60.0f));
        ASSERT_LE(sim.maxPenetration(), 1e-5f) << "penetration at frame " << frame;
    }
}

// ---------------------------------------------------------------------------
// Requirement: bounded peak memory (no allocation while simulating)
// ---------------------------------------------------------------------------

TEST(ClothSim, BoundedMemory) {
    Simulation sim;
    buildCloth(sim, 16, 0.05f, float3(0.0f, 2.0f, 0.0f), 1e-3f);
    buildHair(sim, 4, 16, 0.03f, float3(0.0f, 1.5f, 0.0f), 0.06f, 1e-3f);
    Collider ground;
    ground.type = ColliderType::Plane;
    ground.p0 = float3(0.0f);
    ground.p1 = float3(0.0f, 1.0f, 0.0f);
    sim.addCollider(ground);
    sim.build();

    size_t const footprint = sim.memoryFootprint();
    EXPECT_GT(footprint, 0u);

    gAllocCount.store(0, std::memory_order_relaxed);
    for (int frame = 0; frame < 500; ++frame) {
        ASSERT_EQ(Status::Ok, sim.step(1.0f / 60.0f));
    }
    EXPECT_EQ(0u, gAllocCount.load(std::memory_order_relaxed))
            << "step() must not allocate";
    EXPECT_EQ(footprint, sim.memoryFootprint()) << "memory footprint must be fixed";
}

// ---------------------------------------------------------------------------
// Requirement: abnormal input is recoverable
// ---------------------------------------------------------------------------

TEST(ClothSim, AbnormalInputRecovery) {
    Simulation sim;
    buildCloth(sim, 8, 0.05f, float3(0.0f, 2.0f, 0.0f), 1e-3f);
    Collider ground;
    ground.type = ColliderType::Plane;
    ground.p0 = float3(0.0f);
    ground.p1 = float3(0.0f, 1.0f, 0.0f);
    sim.addCollider(ground);
    sim.build();

    float const nan = std::numeric_limits<float>::quiet_NaN();
    float const inf = std::numeric_limits<float>::infinity();

    // Invalid frame times are rejected without touching the state.
    EXPECT_EQ(Status::InvalidInput, sim.step(nan));
    EXPECT_EQ(Status::InvalidInput, sim.step(-1.0f));
    EXPECT_EQ(Status::InvalidInput, sim.step(0.0f));
    EXPECT_EQ(Status::InvalidInput, sim.step(inf));

    // A huge dt (debugger pause, loading hitch) is clamped, not fatal.
    EXPECT_EQ(Status::Ok, sim.step(100.0f));
    EXPECT_TRUE(allPositionsFinite(sim));

    // Non-finite external forces are ignored.
    sim.addForce(3, float3(nan, 0.0f, 0.0f));
    sim.addForce(3, float3(inf));
    EXPECT_EQ(Status::Ok, sim.step(1.0f / 60.0f));
    EXPECT_TRUE(allPositionsFinite(sim));

    // Non-finite pinned targets are ignored.
    sim.setPinnedPosition(0, float3(nan));
    EXPECT_EQ(Status::Ok, sim.step(1.0f / 60.0f));

    // External corruption of the state (e.g. a bad skinning write) is
    // detected and the last known-good state is restored.
    sim.mutablePositions()[5] = float3(nan);
    EXPECT_EQ(Status::Diverged, sim.step(1.0f / 60.0f));
    EXPECT_TRUE(allPositionsFinite(sim));

    // The simulation keeps running normally afterwards.
    for (int frame = 0; frame < 300; ++frame) {
        ASSERT_EQ(Status::Ok, sim.step(1.0f / 60.0f));
    }
    EXPECT_LE(sim.maxPenetration(), 1e-5f);

    // reset() always brings the cloth back to its rest state.
    sim.mutablePositions()[5] = float3(nan);
    sim.reset();
    EXPECT_TRUE(allPositionsFinite(sim));
    EXPECT_EQ(Status::Ok, sim.step(1.0f / 60.0f));
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
