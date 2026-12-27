#pragma once
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "lang.hook", __VA_ARGS__)

struct Settings {
    bool esp = true, box = true, skeleton = true, lines = false, distance = true;
    bool silent = false, showFov = true, teamCheck = true;
    int aimBone = 0;                                // 0 head, 1 neck, 2 body
    bool infAmmo = false, noRecoil = false, bhop = false, airJump = false;
    bool bhOn = false;
    float jumpSpeed = 4.5f, gravity = 14.0f;
    float fov = 0.20f;                              // radius as a fraction of screen height
    float color[3] = { 0.55f, 0.35f, 1.0f };
};
extern Settings cfg;

namespace Menu {
    void Draw(float w, float h);
    bool Jump(float x, float y);                    // air jump button pressed (UI thread)
    bool Hit(float x, float y);                     // is the point over the menu (UI thread)
}
