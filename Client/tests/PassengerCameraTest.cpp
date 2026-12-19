#include "PassengerCamera.h"
#include "VehicleTransform.h"
#include <iostream>

int main() {
    // Cross the Euler singularity with a banked car. An axis-by-axis
    // blend spins the car instead of taking the short rotation.
    mp::Pose a, b;
    a.pitch = .4f;
    a.yaw = 1.55f;
    b.pitch = .4f - 3.14159265f;
    b.yaw = 1.55f;
    b.roll = 3.14159265f;
    b.x = 2;
    mp::Motion cursor;
    cursor.start(a);
    cursor.enqueue(b);
    Multiplayer::VehicleTransform vehicle;
    vehicle.update(cursor.vehicle(.5), &cursor, 1, .016f, true);
    auto midpoint = glm::quat(glm::vec3(.4f, 1.57079633f, 0));
    if (std::abs(glm::dot(vehicle.rotation, midpoint)) < .999999f || vehicle.position.x != 1)
        return 5;
    vehicle.update(cursor.vehicle(.5), &cursor, 1, .016f, false);
    if (vehicle.position.x <= 1 || vehicle.position.x >= 2)
        return 6;
    for (int i = 0; i < 30; ++i)
        vehicle.update(cursor.vehicle(.3), &cursor, 1, .016f, false);
    if (std::abs(vehicle.position.x - 2) > .001f)
        return 7;
    cursor.start(a);
    vehicle.update(a, &cursor, 2, .016f, false);
    if (vehicle.position.x != 0)
        return 8;
    vehicle.update(b, &cursor, 2, .016f, true);
    if (vehicle.position.x != 2)
        return 9;
    const glm::vec3 chase(0, 2, -6);
    for (int fps : {30, 60, 144}) {
        Multiplayer::PassengerCamera camera;
        glm::vec3 anchor(0);
        for (int frame = 0; frame < fps * 10; ++frame) {
            // Accelerate to 60 mph, turn, then brake. Drop occasional
            // velocity samples and vary the lead of the physics camera.
            float seconds = float(frame) / fps;
            float speed = 26.82f * std::clamp(std::min(seconds - 1.f, 9.f - seconds) * .5f, 0.f, 1.f);
            auto rotation = glm::angleAxis(seconds * .3f, glm::vec3(0, 1, 0));
            anchor += rotation * glm::vec3(0, 0, speed / fps);
            camera.follow(1, anchor, 1.f / fps, frame % 10 ? speed : 0.f);
            float lead = speed * (frame % 2 ? .07f : .17f);
            auto eye = anchor + rotation * (chase + glm::vec3(0, 0, lead));
            auto adjusted = camera.adjust(eye, rotation, 1);
            // The angular filter must follow the turn without building up lag.
            if (std::abs(glm::dot(camera.facing, rotation)) < .99998f)
                return 10;
            if (!(glm::distance(adjusted, anchor + camera.facing * chase) < .01f)) {
                std::cerr << "Passenger camera drift at " << fps << " fps, frame " << frame << '\n';
                return 1;
            }
        }
        const glm::quat identity(1, 0, 0, 0);
        camera.follow(1, anchor, 1.f / fps, 26.f);
        camera.adjust(anchor + chase, identity, 1);
        float worst = 0;
        for (int i = 0; i < fps; ++i) {
            auto shake = glm::angleAxis(i % 2 ? .01f : -.01f, glm::vec3(0, 1, 0));
            camera.follow(1, anchor, 1.f / fps, 26.f);
            auto adjusted = camera.adjust(anchor + shake * chase, shake, 1);
            worst = std::max(worst, std::abs(camera.facing.y));
            if (glm::distance(adjusted, anchor + camera.facing * chase) > .001f)
                return 11;
        }
        if (worst > .0041f)
            return 12;
        auto nearView = anchor + glm::vec3(0, 2, -3);
        if (camera.adjust(nearView, identity, 2) != nearView)
            return 2;
        anchor.x += 20;
        camera.follow(1, anchor, 1.f / fps, 26.f);
        if (camera.adjust(anchor + chase, identity, 2) != anchor + chase)
            return 3;
        camera.follow(2, anchor, 1.f / fps, 26.f);
        if (camera.adjust(anchor, identity, 2) != anchor || camera.ready)
            return 4;
    }
}
