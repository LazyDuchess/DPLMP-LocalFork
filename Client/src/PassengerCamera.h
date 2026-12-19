#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <glm/gtc/quaternion.hpp>

namespace Multiplayer {
// Keep the car at the same camera-space position during travel. Smoothing
// toward every native eye sample also tracks persistent physics drift.
struct PassengerCamera {
    uint32_t car = 0;
    glm::vec3 anchor{}, offset{};
    glm::quat facing{1, 0, 0, 0};
    uintptr_t mode = 0;
    float elapsed = 0, coast = 0;
    bool ready = false;

    void follow(uint32_t id, glm::vec3 position, float dt, float speed) {
        auto travel = glm::distance(anchor, position);
        if (car != id || travel > 10.f) {
            ready = false;
            coast = elapsed = 0;
        } else if (dt > 0) {
            speed = std::max(speed, travel / dt);
        }
        elapsed += dt;
        car = id;
        anchor = position;
        coast = speed > .4f ? .18f : std::max(0.f, coast - dt);
    }

    glm::vec3 adjust(glm::vec3 eye, glm::quat orientation, uintptr_t activeMode) {
        auto rotation = glm::normalize(orientation);
        auto relative = glm::conjugate(rotation) * (eye - anchor);
        // Filter small angular steps in the chase view only. Both the eye
        // and the submitted view basis must use this same rotation.
        if (ready && mode == activeMode && coast > 0 && std::abs(glm::dot(facing, rotation)) > .99f)
            rotation = glm::normalize(glm::slerp(facing, rotation, 1.f - std::exp(-48.f * elapsed)));
        facing = rotation;
        float dt = elapsed;
        elapsed = 0;
        // At speed the native physics camera can lead the rendered car by
        // several metres. Use the actual camera identity to detect switches.
        if (!ready || mode != activeMode || coast == 0) {
            float distance = glm::length(relative);
            if (!(distance > 2.f && distance < 18.f)) {
                ready = false;
                return eye;
            }
            offset = ready && mode == activeMode ? glm::mix(offset, relative, 1.f - std::exp(-12.f * dt))
                                                 : relative;
            mode = activeMode;
            ready = true;
        }
        return anchor + rotation * offset;
    }
};
} // namespace Multiplayer
