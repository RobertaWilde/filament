#ifndef CLOTHSIM_SIMULATION_H
#define CLOTHSIM_SIMULATION_H

#include <math/vec3.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace clothsim {

using filament::math::float3;

// Result of a Simulation::step() call.
enum class Status : uint8_t {
    Ok,             // step succeeded
    InvalidInput,   // frameDt was non-finite or <= 0; the step was skipped
    Diverged,       // non-finite state detected; last known-good state was restored
};

enum class ColliderType : uint8_t {
    Sphere,         // p0 = center, radius = radius
    Capsule,        // p0/p1 = segment endpoints, radius = radius
    Plane,          // p0 = point on plane, p1 = unit normal (solid side)
};

struct Collider {
    ColliderType type = ColliderType::Sphere;
    float3 p0 = {};
    float3 p1 = {};
    float radius = 0.0f;
};

struct Params {
    float gravity = -9.81f;             // m/s^2 along -Y
    float damping = 0.02f;              // velocity damping [0..1]
    float friction = 0.4f;              // contact friction [0..1]
    float maxVelocity = 60.0f;          // hard speed clamp (m/s), prevents blow-ups
    float maxFrameDt = 1.0f / 15.0f;    // frame dt clamp (s), absorbs hitches
    uint32_t subSteps = 8;              // fixed sub-steps per frame
    uint32_t iterations = 2;            // constraint iterations per sub-step
};

// XPBD cloth/hair simulator.
//
// Stability contract:
//  - Unconditionally stable: XPBD constraints + fixed sub-stepping + velocity
//    clamping cannot accumulate energy, so the shape stays stable over
//    arbitrarily long runs.
//  - Bounded cost: step() does a fixed amount of work and never allocates;
//    all memory is reserved by build().
//  - Zero penetration: after step() returns, no particle penetrates any
//    collider (verified by maxPenetration()).
//  - Recoverable: invalid input is rejected or sanitized; if non-finite state
//    is ever detected, the last known-good state is restored automatically.
class Simulation {
public:
    explicit Simulation(Params params = {}) noexcept;
    ~Simulation();

    // --- Setup (call before build()) --------------------------------------

    uint32_t addParticle(float3 position, float inverseMass) noexcept;
    void addDistanceConstraint(uint32_t a, uint32_t b, float compliance) noexcept;
    void addCollider(Collider collider) noexcept;

    // Freezes the memory layout. After build(), no heap allocation happens.
    void build() noexcept;

    // --- Runtime control ---------------------------------------------------

    void pin(uint32_t index) noexcept;
    void setPinnedPosition(uint32_t index, float3 position) noexcept;
    // Accumulates a force (N) applied during the next step() only.
    void addForce(uint32_t index, float3 force) noexcept;

    Status step(float frameDt) noexcept;
    void reset() noexcept;

    // --- Inspection --------------------------------------------------------

    // Largest penetration depth into any collider. 0 means no penetration.
    float maxPenetration() const noexcept;
    float kineticEnergy() const noexcept;
    // Total bytes reserved by the simulation. Constant after build().
    size_t memoryFootprint() const noexcept;

    float3 const* positions() const noexcept { return mPositions.data(); }
    uint32_t particleCount() const noexcept { return uint32_t(mPositions.size()); }

    // Advanced: direct write access for external animation/skinning targets.
    // Non-finite values written here are detected by the next step(), which
    // restores the last known-good state and returns Status::Diverged.
    float3* mutablePositions() noexcept { return mPositions.data(); }

private:
    struct DistanceConstraint {
        uint32_t a, b;
        float restLength;
        float compliance;
    };

    void integrate(float subDt) noexcept;
    void solveDistanceConstraints(float subDt) noexcept;
    void solveColliders() noexcept;
    void updateVelocities(float subDt) noexcept;
    void finalizeColliders(float frameDt) noexcept;
    bool isStateFinite() const noexcept;
    static float projectParticle(float3& p, Collider const& c, float3& normal) noexcept;

    Params mParams;
    std::vector<float3> mPositions;
    std::vector<float3> mPrevPositions;
    std::vector<float3> mRestPositions;
    std::vector<float3> mVelocities;
    std::vector<float3> mForces;
    std::vector<float> mInvMasses;
    std::vector<float3> mGoodPositions;
    std::vector<float3> mGoodVelocities;
    std::vector<DistanceConstraint> mConstraints;
    std::vector<Collider> mColliders;
    bool mBuilt = false;
};

} // namespace clothsim

#endif // CLOTHSIM_SIMULATION_H
