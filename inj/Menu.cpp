#include <stdio.h>
#include <atomic>
#include "common.h"
#include "esp.h"
#include "imgui.h"

Settings cfg;

namespace {
    // index pairs into Esp::Bot::bone
    constexpr int kLinks[][2] = { {0,1},{1,2},{2,3}, {1,4},{4,5},{5,6}, {1,7},{7,8},{8,9},
                                  {3,10},{10,11},{11,12}, {3,13},{13,14},{14,15} };
    // button and menu rects: x0, y0, x1, y1
    std::atomic<float> rects[3][4];                  // 0 open, 1 menu, 2 third person

    bool Inside(int i, float x, float y) { return x >= rects[i][0] && x <= rects[i][2] && y >= rects[i][1] && y <= rects[i][3]; }
    void Clear(int i) { rects[i][0] = 0; rects[i][2] = -1; }

    void StoreRect(int i, bool visible) {
        ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
        rects[i][0] = p.x; rects[i][1] = p.y;
        rects[i][2] = visible ? p.x + s.x : p.x - 1; rects[i][3] = p.y + s.y;
    }

    const char* ConfigPath() {
        static char path[256];
        if (!path[0]) {
            char pkg[128] = {};
            if (FILE* f = fopen("/proc/self/cmdline", "r")) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }
            snprintf(path, sizeof(path), "/data/data/%s/files/lang.hook.bot.cfg", pkg);
        }
        return path;
    }
    void Save() { if (FILE* f = fopen(ConfigPath(), "wb")) { fwrite(&cfg, sizeof(cfg), 1, f); fclose(f); } }
    void Load() {
        if (FILE* f = fopen(ConfigPath(), "rb")) {
            Settings s;
            if (fread(&s, sizeof(s), 1, f) == 1) { if (s.aimBone < 0 || s.aimBone > 2) s.aimBone = 0; s.thirdPerson = false; if (s.aaMode < 0 || s.aaMode > 2) s.aaMode = 0; if (s.chamsStyle < 0 || s.chamsStyle > 3) s.chamsStyle = 0; cfg = s; }
            fclose(f);
        }
    }

    void DrawBots(float w, float h, float u) {
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        ImU32 color = ImGui::GetColorU32(ImVec4(cfg.color[0], cfg.color[1], cfg.color[2], 1.0f));
        auto at = [&](const Esp::Point& p) { return ImVec2(p.x * w, p.y * h); };
        for (const Esp::Bot& b : Esp::Snapshot()) {
            if (cfg.skeleton)
                for (auto& l : kLinks)
                    if (b.bone[l[0]].ok && b.bone[l[1]].ok) dl->AddLine(at(b.bone[l[0]]), at(b.bone[l[1]]), color, 1.5f * u);
            const Esp::Point& head = b.bone[0];
            if (b.target && b.bone[cfg.aimBone].ok) dl->AddLine(ImVec2(w / 2, h / 2), at(b.bone[cfg.aimBone]), IM_COL32(255, 60, 60, 220), 1.5f * u);
            if (!head.ok || !b.bone[12].ok || !b.bone[15].ok) continue;
            float feet = (b.bone[12].y > b.bone[15].y ? b.bone[12].y : b.bone[15].y) * h;
            float height = feet - head.y * h;
            if (height <= 0) continue;
            float x = head.x * w, half = height * 0.25f, top = head.y * h - height * 0.1f;
            if (cfg.box) dl->AddRect(ImVec2(x - half, top), ImVec2(x + half, feet), color, 0, 0, 2 * u);
            if (cfg.lines) dl->AddLine(ImVec2(w / 2, h), ImVec2(x, feet), color, u);
            if (cfg.distance) {
                char text[16];
                snprintf(text, sizeof(text), "%.0f m", b.distance);
                dl->AddText(ImVec2(x - half, feet + 2 * u), IM_COL32_WHITE, text);
            }
        }
    }
}

bool Menu::Hit(float x, float y) {
    for (int i = 0; i < 3; i++)
        if (Inside(i, x, y)) return true;
    return false;
}

void Menu::Draw(float w, float h) {
    static bool open = false, loaded = false;
    if (!loaded) { loaded = true; Load(); }
    float u = h / 540.0f;
    if (cfg.esp) DrawBots(w, h, u);
    if (cfg.silent && cfg.showFov) ImGui::GetBackgroundDrawList()->AddCircle(ImVec2(w / 2, h / 2), cfg.fov * h, IM_COL32(255, 255, 255, 110), 64, u);

    ImGui::SetNextWindowPos(ImVec2(10 * u, 10 * u), ImGuiCond_FirstUseEver);
    ImGui::Begin("##open", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::Button("lang.hook", ImVec2(0, 34 * u))) open = !open;
    StoreRect(0, true);
    ImGui::End();

    if (cfg.tpsButton) {
        ImGui::SetNextWindowPos(ImVec2(10 * u, 60 * u), ImGuiCond_FirstUseEver);
        ImGui::Begin("##tps", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
        if (ImGui::Button(cfg.thirdPerson ? "3rd: on###tpsbtn" : "3rd: off###tpsbtn", ImVec2(70 * u, 34 * u)))
            cfg.thirdPerson = !cfg.thirdPerson;
        StoreRect(2, true);
        ImGui::End();
    } else Clear(2);

    if (!open) { Clear(1); return; }
    ImGui::SetNextWindowPos(ImVec2(w / 2 - 210 * u, h / 2 - 165 * u), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(420 * u, 400 * u));
    ImGui::Begin("lang.hook (bots)", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("esp")) {
            ImGui::Checkbox("enabled", &cfg.esp);
            ImGui::Checkbox("box", &cfg.box);
            ImGui::Checkbox("skeleton", &cfg.skeleton);
            ImGui::Checkbox("lines", &cfg.lines);
            ImGui::Checkbox("distance", &cfg.distance);
            ImGui::ColorEdit3("color", cfg.color, ImGuiColorEditFlags_NoInputs);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("aim")) {
            ImGui::Checkbox("silent aim", &cfg.silent);
            ImGui::Checkbox("show fov", &cfg.showFov);
            ImGui::Combo("bone", &cfg.aimBone, "head\0neck\0body\0");
            ImGui::SliderFloat("fov", &cfg.fov, 0.05f, 0.6f);
            ImGui::Text("shots %d, redirected %d", Esp::ShotsSeen(), Esp::ShotsRedirected());
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("player")) {
            ImGui::Checkbox("no recoil", &cfg.noRecoil);
            ImGui::Checkbox("no spread", &cfg.noSpread);
            ImGui::Checkbox("infinite ammo", &cfg.infAmmo);
            ImGui::Checkbox("air strafe", &cfg.airStrafe);
            ImGui::SliderFloat("strafe speed", &cfg.strafeSpeed, 3.0f, 20.0f);
            ImGui::SliderFloat("strafe accel", &cfg.strafeAccel, 0.2f, 4.0f);
            char mods[96];
            Esp::ModsDebug(mods, sizeof(mods));
            ImGui::TextUnformatted(mods);
            ImGui::Checkbox("bhop (hold jump)", &cfg.bhop);
            ImGui::SliderFloat("bhop speed", &cfg.bhopSpeed, 5.0f, 20.0f);
            ImGui::SliderFloat("jump", &cfg.jumpSpeed, 2.0f, 9.0f);
            ImGui::SliderFloat("gravity", &cfg.gravity, 6.0f, 25.0f);
            ImGui::Checkbox("jump = second input flag", &cfg.swapJumpFlag);
            char debug[96];
            Esp::Debug(debug, sizeof(debug));
            ImGui::TextUnformatted(debug);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("view")) {
            ImGui::Checkbox("third person", &cfg.thirdPerson);
            ImGui::Checkbox("screen button", &cfg.tpsButton);
            ImGui::SliderFloat("distance##tps", &cfg.tpsDistance, 1.0f, 8.0f);
            ImGui::Checkbox("wall check", &cfg.tpsWalls);
            ImGui::Separator();
            ImGui::Checkbox("anti aim", &cfg.antiAim);
            ImGui::Combo("mode", &cfg.aaMode, "static\0jitter\0spin\0");
            ImGui::SliderFloat("yaw", &cfg.aaAngle, -180.0f, 180.0f, "%.0f");
            ImGui::SliderFloat("lean", &cfg.aaPitch, -89.0f, 89.0f, "%.0f");
            ImGui::SliderFloat("spin speed", &cfg.aaSpin, 90.0f, 1440.0f, "%.0f");
            ImGui::Checkbox("show on model (tps)", &cfg.aaVisual);
            char view[96];
            Esp::ViewDebug(view, sizeof(view));
            ImGui::TextUnformatted(view);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("chams")) {
            ImGui::Checkbox("bots", &cfg.chamsEnemy);
            ImGui::SameLine();
            ImGui::ColorEdit3("##c0", cfg.chamsColor, ImGuiColorEditFlags_NoInputs);
            ImGui::Checkbox("hands", &cfg.chamsHands);
            ImGui::SameLine();
            ImGui::ColorEdit3("##c1", cfg.handsColor, ImGuiColorEditFlags_NoInputs);
            ImGui::Checkbox("weapon", &cfg.chamsWeapon);
            ImGui::SameLine();
            ImGui::ColorEdit3("##c2", cfg.weaponColor, ImGuiColorEditFlags_NoInputs);
            ImGui::Combo("style", &cfg.chamsStyle, "flat\0solid\0glass\0glow\0");
            ImGui::Checkbox("bots through walls", &cfg.chamsWalls);
            ImGui::SliderFloat("glass alpha", &cfg.chamsAlpha, 0.1f, 0.9f);
            char chams[96];
            Esp::ChamsDebug(chams, sizeof(chams));
            ImGui::TextUnformatted(chams);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("config")) {
            ImGui::Checkbox("team check", &cfg.teamCheck);
            if (ImGui::Button("save", ImVec2(-1, 0))) Save();
            if (ImGui::Button("load", ImVec2(-1, 0))) Load();
            ImGui::TextUnformatted(Esp::Status());
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    StoreRect(1, true);
    ImGui::End();
}
