#pragma once
#include <d3d9.h>
#include <string>
#include <vector>
namespace Overlay {
struct Label {
    std::string text;
    float x, y;
    int size;
    DWORD color;
    bool center;
    float width = 0, height = 0;
    unsigned entity = 0;
    float elevation = 0;
};
inline std::vector<Label> labels;
inline bool (*projectEntity)(const Label &, float &, float &) = nullptr;
inline float fov = 1.22173048f;
inline unsigned width = 1280, height = 720;
void render(IDirect3DDevice9 *);
} // namespace Overlay
