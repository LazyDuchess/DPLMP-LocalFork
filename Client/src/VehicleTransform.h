#pragma once
#include "mp/Session.h"
#include <glm/gtc/quaternion.hpp>

namespace Multiplayer {
struct VehicleTransform {
    glm::vec3 position{};
    glm::quat rotation{1, 0, 0, 0};
    mp::Id previousOwner = 0;

    static glm::quat orientation(const mp::Pose &p) {
        return glm::quat(glm::vec3(p.pitch, p.yaw, p.roll));
    }

    void update(const mp::Pose &p, const mp::Motion *motion, mp::Id owner, float dt, bool corrected) {
        glm::vec3 target(p.x, p.y, p.z);
        auto q = orientation(p);
        // Interpolate the actual endpoint orientations. Equivalent Euler
        // triples can be far apart when a car banks across +/-90 degrees.
        if (motion && motion->snapshots.size() >= 2) {
            auto &samples = motion->snapshots;
            q = glm::slerp(orientation(samples[0]), orientation(samples[1]), float(motion->phase));
        }
        // Dampen uneven tick arrivals over a fraction of a server tick.
        // Never ease through a teleport, handover or loss of authority.
        if (motion && owner && owner == previousOwner && !corrected && dt > 0 && dt < .1f &&
            glm::distance(target, position) < 10.f) {
            target = glm::mix(position, target, 1.f - std::exp(-60.f * dt));
            q = glm::slerp(rotation, q, 1.f - std::exp(-42.f * dt));
        }
        previousOwner = motion ? owner : 0;
        position = target;
        rotation = glm::normalize(q);
    }
    glm::mat4 matrix() const {
        auto m = glm::mat4_cast(rotation);
        m[3] = glm::vec4(position, 1);
        return m;
    }
};
} // namespace Multiplayer
