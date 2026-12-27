#pragma once
#include <vector>

namespace Esp {
    constexpr int kBones = 16;
    // normalized screen coords, origin top-left
    struct Point { float x, y; bool ok; };
    struct Bot { Point bone[kBones]; float distance; bool target; };
    void Install();
    std::vector<Bot> Snapshot();
    const char* Status();
    void Debug(char* out, int size);                 // state of the local player mods
    int ShotsSeen();
    int ShotsRedirected();
}
