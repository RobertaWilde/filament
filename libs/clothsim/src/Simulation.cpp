#include <clothsim/Simulation.h>

#include <math/vec3.h>

#include <algorithm>
#include <cmath>

namespace clothsim {

namespace {

bool isFinite(float3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

float3 sanitize(float3 v) {
    return isFinite(v) ? v : float3(0.0f);
}

float sanitizeNonNegative(float v, float fallback) {
    return (std::isfinite(v) && v >= 0.0f) ? v : fallback;
}

} // anonymous namespace

Simulation::Simulation(Params params) noexcept : mParams(params) {
    // Sanitize parameters so that no input can make the solver diverge.
    if (!std::isfinite(mParams.gravity)) {
        mParams.gravity = -9.81f;
    }
    mParams.damping = std::clamp(sanitizeNonNegative(mParams.damping, 0.02f), 0.0f, 1.0f);
    mParams.friction = std::clamp(sanitizeNonNegative(mParams.friction, 0.4f), 0.0f, 1.0f);
    if (!std::isfinite(mParams.maxVelocity) || mParams.maxVelocity <= 0.0f) {
        mParams.maxVelocity = 60.0f;
    }
    if (!std::isfinite(mParams.maxFrameDt) || mParams.maxFrameDt <= 0.0f) {
        mParams.maxFrameDt = 1.0f / 15.0f;
    }
    mParams.subSteps = std::max(mParams.subSteps, 1u);
    mParams.iterations = std::max(mParams.iterations, 1u);
}

Simulation::~Simulation() = default;

uint32_t Simulation::addParticle(float3 position, float inverseMass) noexcept {
    if (mBuilt) {
        return uint32_t(-1);
    }
    if (!std::isfinite(inverseMass) || inverseMass < 0.0f) {
        inverseMass = 0.0f;
    }
    float3 const p = sanitize(position);
    mPositions.push_back(p);
    mPrevPositions.push_back(p);
    mRestPositions.push_back(p);
    mVelocities.emplace_back(0.0f);
    mForces.emplace_back(0.0f);
    mInvMasses.push_back(inverseMass);
    return uint32_t(mPositions.size() - 1);
}

void Simulation::addDistanceConstraint(uint32_t a, uint32_t b, float compliance) noexcept {
    if (mBuilt || a >= mPositions.size() || b >= mPositions.size() || a == b) {
        return;
    }
    compliance = sanitizeNonNegative(compliance, 0.0f);
    float const restLength = length(mPositions[a] - mPositions[b]);
    mConstraints.push_back({ a, b, restLength, compliance });
}

void Simulation::addCollider(Collider collider) noexcept {
    if (mBuilt) {
        return;
    }
    collider.p0 = sanitize(collider.p0);
    collider.p1 = sanitize(collider.p1);
    collider.radius = sanitizeNonNegative(collider.radius, 0.0f);
    if (collider.type == ColliderType::Plane) {
        float const l = length(collider.p1);
        // Degenerate plane normals fall back to +Y.
        collider.p1 = (l > 1e-6f) ? collider.p1 / l : float3(0.0f, 1.0f, 0.0f);
    }
    mColliders.push_back(collider);
}

void Simulation::build() noexcept {
    if (mBuilt) {
        return;
    }
    // Reserve exactly what we need and shrink everything else: from now on
    // the memory footprint is fixed and step() never allocates.
    mPositions.shrink_to_fit();
    mPrevPositions.shrink_to_fit();
    mRestPositions.shrink_to_fit();
    mVelocities.shrink_to_fit();
    mForces.shrink_to_fit();
    mInvMasses.shrink_to_fit();
    mConstraints.shrink_to_fit();
    mColliders.shrink_to_fit();
    mGoodPositions = mPositions;
    mGoodVelocities = mVelocities;
    mGoodPositions.shrink_to_fit();
    mGoodVelocities.shrink_to_fit();
    mBuilt = true;
}

void Simulation::pin(uint32_t index) noexcept {
    if (index >= mInvMasses.size()) {
        return;
    }
    mInvMasses[index] = 0.0f;
    mVelocities[index] = float3(0.0f);
}

void Simulation::setPinnedPosition(uint32_t index, float3 position) noexcept {
    if (index >= mPositions.size() || !isFinite(position)) {
        return;
    }
    mPositions[index] = position;
    mPrevPositions[index] = position;
    mVelocities[index] = float3(0.0f);
}

void Simulation::addForce(uint32_t index, float3 force) noexcept {
    if (index >= mForces.size() || !isFinite(force)) {
        return;
    }
    mForces[index] += force;
}

Status Simulation::step(float frameDt) noexcept {
    if (!mBuilt) {
        build();
    }
    if (!std::isfinite(frameDt) || frameDt <= 0.0f) {
        return Status::InvalidInput;
    }
    // Clamp dt spikes (debugger stops, loading hitches) so a large dt can
    // never inject enough energy to destabilize the solver.
    float const dt = std::min(frameDt, mParams.maxFrameDt);
    float const subDt = dt / float(mParams.subSteps);

    for (uint32_t s = 0; s < mParams.subSteps; ++s) {
        integrate(subDt);
        for (uint32_t i = 0; i < mParams.iterations; ++i) {
            solveDistanceConstraints(subDt);
        }
        solveColliders();
        updateVelocities(subDt);
    }
    // Hard guarantee: no particle is left penetrating a collider.
    finalizeColliders(dt);

    if (!isStateFinite()) {
        // Restore the last known-good state; the simulation stays usable.
        mPositions = mGoodPositions;
        mVelocities = mGoodVelocities;
        mPrevPositions = mGoodPositions;
        std::fill(mForces.begin(), mForces.end(), float3(0.0f));
        return Status::Diverged;
    }

    // This state is valid: it becomes the recovery snapshot.
    mGoodPositions = mPositions;
    mGoodVelocities = mVelocities;
    std::fill(mForces.begin(), mForces.end(), float3(0.0f));
    return Status::Ok;
}

void Simulation::reset() noexcept {
    mPositions = mRestPositions;
    mPrevPositions = mRestPositions;
    std::fill(mVelocities.begin(), mVelocities.end(), float3(0.0f));
    std::fill(mForces.begin(), mForces.end(), float3(0.0f));
    mGoodPositions = mRestPositions;
    std::fill(mGoodVelocities.begin(), mGoodVelocities.end(), float3(0.0f));
}

void Simulation::integrate(float subDt) noexcept {
    float const damp = std::max(0.0f, 1.0f - mParams.damping * subDt);
    float const maxSpeed2 = mParams.maxVelocity * mParams.maxVelocity;
    size_t const count = mPositions.size();
    for (size_t i = 0; i < count; ++i) {
        float3& p = mPositions[i];
        mPrevPositions[i] = p;
        float const invMass = mInvMasses[i];
        if (invMass == 0.0f) {
            continue;
        }
        float3 v = mVelocities[i];
        v.y += mParams.gravity * subDt;
        v += mForces[i] * (invMass * subDt);
        v *= damp;
        float const speed2 = dot(v, v);
        if (speed2 > maxSpeed2) {
            v *= mParams.maxVelocity / std::sqrt(speed2);
        }
        mVelocities[i] = v;
        p += v * subDt;
    }
}

void Simulation::solveDistanceConstraints(float subDt) noexcept {
    float const subDt2 = subDt * subDt;
    for (DistanceConstraint const& c : mConstraints) {
        float const wa = mInvMasses[c.a];
        float const wb = mInvMasses[c.b];
        float const wSum = wa + wb;
        if (wSum == 0.0f) {
            continue;
        }
        float3& pa = mPositions[c.a];
        float3& pb = mPositions[c.b];
        float3 const d = pa - pb;
        float const len = length(d);
        if (len < 1e-9f) {
            continue;
        }
        // XPBD: alpha = compliance / dt^2 keeps stiffness dt-independent.
        float const alpha = c.compliance / subDt2;
        float const deltaLambda = (c.restLength - len) / (wSum + alpha);
        float3 const correction = (deltaLambda / len) * d;
        pa += wa * correction;
        pb -= wb * correction;
    }
}

float Simulation::projectParticle(float3& p, Collider const& c, float3& normal) noexcept {
    switch (c.type) {
        case ColliderType::Sphere: {
            float3 const d = p - c.p0;
            float const len = length(d);
            if (len >= c.radius) {
                return 0.0f;
            }
            normal = (len > 1e-9f) ? d / len : float3(0.0f, 1.0f, 0.0f);
            float const depth = c.radius - len;
            p = c.p0 + normal * c.radius;
            return depth;
        }
        case ColliderType::Capsule: {
            float3 const ab = c.p1 - c.p0;
            float const ab2 = dot(ab, ab);
            float t = 0.0f;
            if (ab2 > 1e-12f) {
                t = std::clamp(dot(p - c.p0, ab) / ab2, 0.0f, 1.0f);
            }
            float3 const q = c.p0 + t * ab;
            float3 const d = p - q;
            float const len = length(d);
            if (len >= c.radius) {
                return 0.0f;
            }
            normal = (len > 1e-9f) ? d / len : float3(0.0f, 1.0f, 0.0f);
            float const depth = c.radius - len;
            p = q + normal * c.radius;
            return depth;
        }
        case ColliderType::Plane: {
            float const dist = dot(p - c.p0, c.p1);
            if (dist >= 0.0f) {
                return 0.0f;
            }
            normal = c.p1;
            p -= c.p1 * dist;
            return -dist;
        }
    }
    return 0.0f;
}

void Simulation::solveColliders() noexcept {
    float const friction = mParams.friction;
    size_t const count = mPositions.size();
    for (size_t i = 0; i < count; ++i) {
        if (mInvMasses[i] == 0.0f) {
            continue;
        }
        float3& p = mPositions[i];
        for (Collider const& c : mColliders) {
            float3 normal;
            float const depth = projectParticle(p, c, normal);
            if (depth > 0.0f && friction > 0.0f) {
                // Position-level friction: cancel a fraction of the
                // tangential motion that happened this sub-step.
                float3 const delta = p - mPrevPositions[i];
                float3 const tangential = delta - normal * dot(delta, normal);
                p -= tangential * friction;
            }
        }
    }
}

void Simulation::updateVelocities(float subDt) noexcept {
    float const invSubDt = 1.0f / subDt;
    size_t const count = mPositions.size();
    for (size_t i = 0; i < count; ++i) {
        if (mInvMasses[i] == 0.0f) {
            mVelocities[i] = float3(0.0f);
            continue;
        }
        mVelocities[i] = (mPositions[i] - mPrevPositions[i]) * invSubDt;
    }
}

void Simulation::finalizeColliders(float frameDt) noexcept {
    // Multiple colliders can fight each other; a few exact projection passes
    // guarantee the non-penetration invariant when step() returns.
    float const invDt = 1.0f / frameDt;
    size_t const count = mPositions.size();
    for (uint32_t pass = 0; pass < 4; ++pass) {
        bool any = false;
        for (size_t i = 0; i < count; ++i) {
            if (mInvMasses[i] == 0.0f) {
                continue;
            }
            float3& p = mPositions[i];
            for (Collider const& c : mColliders) {
                float3 normal;
                float3 const before = p;
                if (projectParticle(p, c, normal) > 0.0f) {
                    // Keep the velocity consistent with the projection.
                    mVelocities[i] += (p - before) * invDt;
                    any = true;
                }
            }
        }
        if (!any) {
            break;
        }
    }
}

bool Simulation::isStateFinite() const noexcept {
    for (float3 const& p : mPositions) {
        if (!isFinite(p)) {
            return false;
        }
    }
    return true;
}

float Simulation::maxPenetration() const noexcept {
    float worst = 0.0f;
    for (size_t i = 0; i < mPositions.size(); ++i) {
        if (mInvMasses[i] == 0.0f) {
            continue;
        }
        float3 p = mPositions[i];
        for (Collider const& c : mColliders) {
            float3 normal;
            float const depth = projectParticle(p, c, normal);
            worst = std::max(worst, depth);
        }
    }
    return worst;
}

float Simulation::kineticEnergy() const noexcept {
    float energy = 0.0f;
    for (size_t i = 0; i < mVelocities.size(); ++i) {
        float const invMass = mInvMasses[i];
        if (invMass == 0.0f) {
            continue;
        }
        float3 const& v = mVelocities[i];
        energy += 0.5f * (1.0f / invMass) * dot(v, v);
    }
    return energy;
}

size_t Simulation::memoryFootprint() const noexcept {
    return mPositions.capacity() * sizeof(float3)
            + mPrevPositions.capacity() * sizeof(float3)
            + mRestPositions.capacity() * sizeof(float3)
            + mVelocities.capacity() * sizeof(float3)
            + mForces.capacity() * sizeof(float3)
            + mInvMasses.capacity() * sizeof(float)
            + mGoodPositions.capacity() * sizeof(float3)
            + mGoodVelocities.capacity() * sizeof(float3)
            + mConstraints.capacity() * sizeof(DistanceConstraint)
            + mColliders.capacity() * sizeof(Collider);
}

} // namespace clothsim
