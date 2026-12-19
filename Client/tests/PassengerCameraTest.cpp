#include "PassengerCamera.h"
#include <iostream>

int main() {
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
            if (!(glm::distance(adjusted, anchor + rotation * chase) < .01f)) {
                std::cerr << "Passenger camera drift at " << fps << " fps, frame " << frame << '\n';
                return 1;
            }
        }
        const glm::quat identity(1, 0, 0, 0);
        camera.follow(1, anchor, 1.f / fps, 26.f);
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
