// Bot-only ESP and silent aim: both see only players that own a BotPlayerController (the AI brain).
// Everything is resolved by name through the il2cpp API, no RVAs.
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <map>
#include <mutex>
#include "common.h"
#include "dobby.h"
#include "elfsym.h"
#include "esp.h"

namespace {
    constexpr uint32_t kStaleMs = 100;
    constexpr float kLocalRadius = 1.0f;            // a shot starting this close to the camera is ours
    // obfuscated names from dump.cs
    constexpr const char* kBotField = "<cfiy>k__BackingField";
    constexpr const char* kTeamField = "<cfio>k__BackingField";
    constexpr const char* kShotMethod = "xqw";      // cfo GunController.xqw(int, Vector3, Vector3)
    // order matters: menu.cpp links these by index
    constexpr const char* kBoneNames[Esp::kBones] = {
        "Head", "Neck", "Spine1", "Hip",
        "LeftUpperarm", "LeftForearm", "LeftHand", "RightUpperarm", "RightForearm", "RightHand",
        "LeftUpLeg", "LeftLeg", "LeftFoot", "RightUpLeg", "RightLeg", "RightFoot" };

    struct Vector3 { float x, y, z; };
    Vector3 Sub(Vector3 a, Vector3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    float Length(Vector3 v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }

    struct Target { Esp::Bot draw; Vector3 head; float fromCenter; int team; uint32_t time; };

    void* (*Invoke)(void*, void*, void**, void**);
    void *mMainCamera, *mWorldToScreen, *mPosition, *mTransform, *mWidth, *mHeight;
    size_t oBot, oTeam, oBiped, oBone[Esp::kBones];

    std::mutex lock;
    std::map<void*, Target> bots;
    std::atomic<int> localTeam{-1}, seen{0}, redirected{0};
    const char* state = "waiting";

    uint32_t NowMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000u + t.tv_nsec / 1000000u; }
    void* Ptr(void* obj, size_t offset) { return *(void**)((uintptr_t)obj + offset); }

    void* Call(void* method, void* obj, void* arg = nullptr) {
        void* args[1] = { arg };
        void* exc = nullptr;
        void* result = Invoke(method, obj, args, &exc);
        return exc ? nullptr : result;
    }
    template <class T> bool Value(void* method, void* obj, T& out, void* arg = nullptr) {
        void* boxed = Call(method, obj, arg);
        if (!boxed) return false;
        memcpy(&out, (char*)boxed + 0x10, sizeof(T));     // unbox
        return true;
    }
    bool CameraPosition(void*& camera, Vector3& pos) {
        camera = Call(mMainCamera, nullptr);
        if (!camera) return false;
        void* transform = Call(mTransform, camera);
        return transform && Value(mPosition, transform, pos);
    }

    // game thread
    void Sample(void* player) {
        void* biped = Ptr(player, oBiped);
        if (!biped) return;
        void* headBone = Ptr(biped, oBone[0]);
        void* camera;
        Vector3 eye, head;
        if (!headBone || !CameraPosition(camera, eye) || !Value(mPosition, headBone, head)) return;
        int team = *(uint8_t*)((uintptr_t)player + oTeam);
        if (!Ptr(player, oBot)) {                         // humans are never stored
            if (Length(Sub(head, eye)) < kLocalRadius) localTeam = team;
            return;
        }
        int width = 0, height = 0;
        if (!Value(mWidth, nullptr, width) || !Value(mHeight, nullptr, height) || width <= 0 || height <= 0) return;

        Target t = {};
        t.head = head;
        t.team = team;
        t.draw.distance = Length(Sub(head, eye));
        t.fromCenter = 1e9f;
        for (int i = 0; i < Esp::kBones; i++) {
            if (!cfg.skeleton && i != 0 && i != 12 && i != 15) continue;   // box needs head and feet
            void* bone = Ptr(biped, oBone[i]);
            Vector3 world, screen;
            if (!bone || !Value(mPosition, bone, world) || !Value(mWorldToScreen, camera, screen, &world) || screen.z <= 0) continue;
            // Unity screen origin is bottom-left, so Y is flipped
            t.draw.bone[i] = { screen.x / width, 1.0f - screen.y / height, true };
            if (i == 0) t.fromCenter = hypotf(screen.x - width / 2.0f, screen.y - height / 2.0f) / height;
        }
        t.time = NowMs();
        std::lock_guard<std::mutex> g(lock);
        bots[player] = t;
    }

    bool Enemy(const Target& t) { return !cfg.teamCheck || t.team != localTeam; }

    void (*old_Update)(void*, void*);
    void hook_Update(void* self, void* method) {
        old_Update(self, method);
        if (cfg.esp || cfg.silent) Sample(self);
    }

    void* (*old_Shot)(void*, int, Vector3, Vector3, void*);
    void* hook_Shot(void* self, int a, Vector3 origin, Vector3 aim, void* method) {
        seen++;
        void* camera;
        Vector3 eye;
        if (cfg.silent && CameraPosition(camera, eye) && Length(Sub(origin, eye)) < kLocalRadius) {
            float best = cfg.fov;
            Vector3 target;
            bool found = false;
            {
                std::lock_guard<std::mutex> g(lock);
                uint32_t now = NowMs();
                for (auto& it : bots) {
                    const Target& t = it.second;
                    if (now - t.time > kStaleMs || !Enemy(t) || t.fromCenter > best) continue;
                    best = t.fromCenter;
                    target = t.head;
                    found = true;
                }
            }
            if (found) {
                Vector3 to = Sub(target, origin);
                float len = Length(to);
                if (len > 0.01f) {
                    // the second vector is either a unit direction or an end point, keep its kind
                    float size = Length(aim);
                    if (fabsf(size - 1.0f) < 0.01f) aim = { to.x / len, to.y / len, to.z / len };
                    else {
                        float reach = Length(Sub(aim, origin)) / len;
                        aim = { origin.x + to.x * reach, origin.y + to.y * reach, origin.z + to.z * reach };
                    }
                    redirected++;
                }
            }
        }
        return old_Shot(self, a, origin, aim, method);
    }
}

namespace Esp {
    const char* Status() { return state; }
    int ShotsSeen() { return seen; }
    int ShotsRedirected() { return redirected; }

    std::vector<Bot> Snapshot() {
        std::vector<Bot> out;
        std::lock_guard<std::mutex> g(lock);
        uint32_t now = NowMs();
        for (auto it = bots.begin(); it != bots.end();) {
            if (now - it->second.time > kStaleMs) it = bots.erase(it);
            else { if (Enemy(it->second)) out.push_back(it->second.draw); ++it; }
        }
        return out;
    }

    void Install() {
        auto sym = [](const char* name) -> void* {
            SymQuery q = { "libil2cpp.so", name, nullptr, false };
            dl_iterate_phdr(SymVisit, &q);
            return q.out;
        };
#define API(var, name, ret, ...) auto var = (ret (*)(__VA_ARGS__))sym(name); if (!var) { state = "no export: " name; return; }
        API(domain, "il2cpp_domain_get", void*)
        API(attach, "il2cpp_thread_attach", void*, void*)
        API(detach, "il2cpp_thread_detach", void, void*)
        API(assemblies, "il2cpp_domain_get_assemblies", void**, void*, size_t*)
        API(image, "il2cpp_assembly_get_image", void*, void*)
        API(fromName, "il2cpp_class_from_name", void*, void*, const char*, const char*)
        API(method, "il2cpp_class_get_method_from_name", void*, void*, const char*, int)
        API(field, "il2cpp_class_get_field_from_name", void*, void*, const char*)
        API(offset, "il2cpp_field_get_offset", size_t, void*)
        API(invoke, "il2cpp_runtime_invoke", void*, void*, void*, void**, void**)
#undef API
        Invoke = invoke;
        // detach on every exit path: an attached thread that just dies takes the game with it
        struct Attached { void* thread; void (*detach)(void*); ~Attached() { detach(thread); } } guard{ attach(domain()), detach };
        size_t n = 0;
        void** list = assemblies(domain(), &n);
        // FILL: namespace of a class if status says "class not found" (see "// Namespace:" above it in dump.cs)
        const char* spaces[] = { "", "Chillow.StandChillow.Player", "Chillow.StandChillow.Inventory.Gun", "UnityEngine" };
        auto klass = [&](const char* name) -> void* {
            for (const char* ns : spaces)
                for (size_t i = 0; i < n; i++)
                    if (void* k = fromName(image(list[i]), ns, name)) return k;
            return nullptr;
        };
        void* player = klass("PlayerController");
        void* biped = klass("BipedMap");
        void* camera = klass("Camera");
        void* component = klass("Component");
        void* transform = klass("Transform");
        void* screen = klass("Screen");
        if (!player || !biped || !camera || !component || !transform || !screen) { state = "class not found"; return; }

        auto off = [&](void* k, const char* name, size_t& out) {
            void* f = field(k, name);
            if (f) out = offset(f);
            return f != nullptr;
        };
        if (!off(player, kBotField, oBot) || !off(player, kTeamField, oTeam) || !off(player, "_characterBiped", oBiped)) {
            state = "field not found"; return;
        }
        for (int i = 0; i < kBones; i++)
            if (!off(biped, kBoneNames[i], oBone[i])) { state = "bone not found"; return; }

        mMainCamera    = method(camera, "get_main", 0);
        mWorldToScreen = method(camera, "WorldToScreenPoint", 1);
        mTransform     = method(component, "get_transform", 0);
        mPosition      = method(transform, "get_position", 0);
        mWidth         = method(screen, "get_width", 0);
        mHeight        = method(screen, "get_height", 0);
        void* update   = method(player, "Update", 0);
        if (!mMainCamera || !mWorldToScreen || !mTransform || !mPosition || !mWidth || !mHeight || !update) {
            state = "method not found"; return;
        }
        DobbyHook(*(void**)update, (void*)hook_Update, (void**)&old_Update);
        state = "esp ready";

        void* gun = klass("GunController");
        void* shot = gun ? method(gun, kShotMethod, 3) : nullptr;
        if (!shot) { state = "esp ready, shot method not found"; return; }
        DobbyHook(*(void**)shot, (void*)hook_Shot, (void**)&old_Shot);
        state = "ready";
    }
}
