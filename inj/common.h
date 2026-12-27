#pragma once
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "lang.hook", __VA_ARGS__)

struct Settings {
    bool esp = true, box = true, skeleton = true, lines = false, distance = true;
    bool silent = false, showFov = true, teamCheck = true;
    bool wallShot = false;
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
    bool headDot = false, boxFill = false, rainbow = false;
    bool worldFov = false, sky = false, fog = false, ambient = false, crosshair = false, watermark = true;
    float fovValue = 90.0f, fogStart = 10.0f, fogEnd = 80.0f, night = 0.0f, crossSize = 8.0f, crossGap = 4.0f;
    float skyColor[3] = { 0.10f, 0.05f, 0.22f }, fogColor[3] = { 0.45f, 0.30f, 0.65f };
    float ambientColor[3] = { 0.55f, 0.50f, 0.85f }, crossColor[3] = { 0.2f, 1.0f, 0.4f };
};
extern Settings cfg;

namespace Menu {
    void Draw(float w, float h);
    bool Hit(float x, float y);                     // is the point over the menu (UI thread)
}
