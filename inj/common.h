#pragma once
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "lang.hook", __VA_ARGS__)

struct Settings {
    bool esp = true, box = true, skeleton = true, lines = false, distance = true;
    bool silent = false, showFov = true, teamCheck = true;
    int aimBone = 0;                                // 0 head, 1 neck, 2 body
    bool noRecoil = false, bhop = false;
    bool swapJumpFlag = false;
    float bhopSpeed = 10.0f;
    bool thirdPerson = false, antiAim = false;
    float tpsDistance = 3.0f;
    bool tpsWalls = true, aaVisual = true;
    int aaMode = 0;                                 // 0 static, 1 jitter, 2 spin
    float aaAngle = 180.0f, aaPitch = 45.0f, aaSpin = 720.0f;
    float jumpSpeed = 4.5f, gravity = 14.0f;
    bool noSpread = false, infAmmo = false, airStrafe = false, tpsButton = true;
    float strafeSpeed = 7.0f, strafeAccel = 1.0f;
    bool chamsEnemy = false, chamsHands = false, chamsWeapon = false, chamsWalls = true;
    int chamsStyle = 0;                             // 0 flat, 1 solid, 2 glass, 3 glow
    float chamsAlpha = 0.45f;
    float chamsColor[3] = { 1.0f, 0.2f, 0.3f }, handsColor[3] = { 0.2f, 0.9f, 1.0f }, weaponColor[3] = { 1.0f, 0.8f, 0.1f };
    float fov = 0.20f;                              // radius as a fraction of screen height
    float color[3] = { 0.55f, 0.35f, 1.0f };
};
extern Settings cfg;

namespace Menu {
    void Draw(float w, float h);
    bool Hit(float x, float y);                     // is the point over the menu (UI thread)
}
