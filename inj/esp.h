#pragma once
#include <stdint.h>
#include <vector>

namespace Esp {
    constexpr int kBones = 16;
    // normalized screen coords, origin top-left
    struct Point { float x, y; bool ok; };
    struct Bot { Point bone[kBones]; float distance; bool target; };
    void Install(uintptr_t il2cppBase);
    std::vector<Bot> Snapshot();
    const char* Status();
    void Debug(char* out, int size);                 // state of the local player mods
    void ViewDebug(char* out, int size);             // third person / anti aim state
    void ModsDebug(char* out, int size);             // infinite ammo / air strafe state
    void ChamsDebug(char* out, int size);
    void WorldDebug(char* out, int size);
    void WallDebug(char* out, int size);
    int ShotsSeen();
    int ShotsRedirected();
}
