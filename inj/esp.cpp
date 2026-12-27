// Bot-only ESP. A player is drawn only if it owns a BotPlayerController (the AI brain).
// Everything is resolved by name through the il2cpp API, no RVAs.
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <map>
#include <mutex>
#include "common.h"
#include "dobby.h"
#include "elfsym.h"
#include "esp.h"

namespace {
    constexpr uint32_t kStaleMs = 100;
    // obfuscated name from dump.cs: PlayerController -> BotPlayerController backing field
    constexpr const char* kBotField = "<cfiy>k__BackingField";

    struct Vector3 { float x, y, z; };

    void* (*Invoke)(void*, void*, void**, void**);
    void* mMainCamera, *mWorldToScreen, *mPosition, *mWidth, *mHeight;
    size_t oBot, oBiped, oHead, oLeftFoot, oRightFoot;

    std::mutex lock;
    std::map<void*, std::pair<Esp::Box, uint32_t>> boxes;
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

    // game thread
    void Sample(void* player) {
        if (!Ptr(player, oBot)) return;                   // humans stop here
        void* biped = Ptr(player, oBiped);
        if (!biped) return;
        void* head = Ptr(biped, oHead);
        void* left = Ptr(biped, oLeftFoot);
        void* right = Ptr(biped, oRightFoot);
        void* camera = Call(mMainCamera, nullptr);
        if (!head || !left || !right || !camera) return;

        Vector3 h, l, r, sh, sf;
        int width = 0, height = 0;
        if (!Value(mPosition, head, h) || !Value(mPosition, left, l) || !Value(mPosition, right, r)) return;
        Vector3 feet = { (l.x + r.x) / 2, l.y < r.y ? l.y : r.y, (l.z + r.z) / 2 };
        if (!Value(mWorldToScreen, camera, sh, &h) || !Value(mWorldToScreen, camera, sf, &feet)) return;
        if (!Value(mWidth, nullptr, width) || !Value(mHeight, nullptr, height) || width <= 0 || height <= 0) return;

        std::lock_guard<std::mutex> g(lock);
        if (sh.z <= 0 || sf.z <= 0) { boxes.erase(player); return; }
        // Unity screen origin is bottom-left, so Y is flipped
        boxes[player] = { { sf.x / width, 1.0f - sh.y / height, 1.0f - sf.y / height }, NowMs() };
    }

    void (*old_Update)(void*, void*);
    void hook_Update(void* self, void* method) {
        old_Update(self, method);
        if (Esp::enabled) Sample(self);
    }
}

namespace Esp {
    bool enabled = false;
    const char* Status() { return state; }

    std::vector<Box> Snapshot() {
        std::vector<Box> out;
        std::lock_guard<std::mutex> g(lock);
        uint32_t now = NowMs();
        for (auto it = boxes.begin(); it != boxes.end();) {
            if (now - it->second.second > kStaleMs) it = boxes.erase(it);
            else { out.push_back(it->second.first); ++it; }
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
        auto klass = [&](const char* name, const char* const* spaces) -> void* {
            for (const char* const* ns = spaces; *ns; ns++)
                for (size_t i = 0; i < n; i++)
                    if (void* k = fromName(image(list[i]), *ns, name)) return k;
            return nullptr;
        };
        // FILL: namespace of a class if status says "class not found" (see "// Namespace:" above it in dump.cs)
        const char* game[] = { "", "Chillow.StandChillow.Player", nullptr };
        const char* unity[] = { "UnityEngine", nullptr };
        void* player = klass("PlayerController", game);
        void* biped = klass("BipedMap", game);
        void* camera = klass("Camera", unity);
        void* transform = klass("Transform", unity);
        void* screen = klass("Screen", unity);
        if (!player || !biped || !camera || !transform || !screen) { state = "class not found"; return; }

        auto off = [&](void* k, const char* name, size_t& out) {
            void* f = field(k, name);
            if (f) out = offset(f);
            return f != nullptr;
        };
        if (!off(player, kBotField, oBot) || !off(player, "_characterBiped", oBiped) || !off(biped, "Head", oHead) ||
            !off(biped, "LeftFoot", oLeftFoot) || !off(biped, "RightFoot", oRightFoot)) { state = "field not found"; return; }

        mMainCamera    = method(camera, "get_main", 0);
        mWorldToScreen = method(camera, "WorldToScreenPoint", 1);
        mPosition      = method(transform, "get_position", 0);
        mWidth         = method(screen, "get_width", 0);
        mHeight        = method(screen, "get_height", 0);
        void* update   = method(player, "Update", 0);
        if (!mMainCamera || !mWorldToScreen || !mPosition || !mWidth || !mHeight || !update) { state = "method not found"; return; }

        DobbyHook(*(void**)update, (void*)hook_Update, (void**)&old_Update);
        state = "ready";
        LOGI("esp installed");
    }
}
