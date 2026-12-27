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
    std::atomic<float> rects[2][4];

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
            if (fread(&s, sizeof(s), 1, f) == 1) cfg = s;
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
    for (auto& r : rects)
        if (x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]) return true;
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

    if (!open) { rects[1][2] = -1; rects[1][0] = 0; return; }
    ImGui::SetNextWindowPos(ImVec2(w / 2 - 210 * u, h / 2 - 165 * u), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(420 * u, 330 * u));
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
            ImGui::SliderFloat("fov", &cfg.fov, 0.05f, 0.6f);
            ImGui::Text("shots %d, redirected %d", Esp::ShotsSeen(), Esp::ShotsRedirected());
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
