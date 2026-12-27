// Bot-only ESP and silent aim (both see only players that own a BotPlayerController) plus local player mods.
// Everything is resolved by name through the il2cpp API, no RVAs.
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <map>
#include <mutex>
#include <vector>
#include "common.h"
#include "dobby.h"
#include "elfsym.h"
#include "esp.h"

namespace {
    constexpr uint32_t kStaleMs = 100;              // player not updated for this long: dead or gone
    constexpr uint32_t kFrameMs = 300;              // no frame sampled for this long: left the match
    constexpr int kAimBones[] = { 0, 1, 2 };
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

    struct Target { Esp::Bot draw; Vector3 head; Vector3 aim[3]; float fromCenter; int team; };

    void* (*Invoke)(void*, void*, void**, void**);
    void *mMainCamera, *mToViewport, *mPosition, *mTransform, *mWidth, *mHeight, *mGrounded, *mDeltaTime;
    void* (*ClassOf)(void*);
    bool (*IsA)(void*, void*);
    void* gunClass;
    size_t oWeaponry, oWeapon, oMagazine, oReserve, oParams, oRecoil, oHorizontal, oVertical, oKick, oMovement, oController;
    size_t oBot, oTeam, oBiped, oBone[Esp::kBones];

    std::mutex lock;
    std::vector<Target> bots;                        // rebuilt every frame
    uint32_t published = 0;
    std::map<void*, uint32_t> alive;                 // game thread only
    void* localPlayer = nullptr;
    uint32_t localSeen = 0;
    std::atomic<int> localTeam{-1}, seen{0}, redirected{0};
    bool jumpHeld = false, jumpPress = false, flagA = false, flagB = false;
    int moves = 0, inputs = 0, ammoLeft = -1;
    void *mFind, *tManager, *manager;
    size_t oLocal, oInputA, oInputB;
    const char* state = "waiting";

    // breadcrumbs for crashes: the last line in the file is the last step that was reached
    void Trace(const char* step) {
        static char path[256];
        if (!path[0]) {
            char pkg[128] = {};
            if (FILE* f = fopen("/proc/self/cmdline", "r")) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }
            snprintf(path, sizeof(path), "/sdcard/Android/data/%s/files/lang.hook.log", pkg);
            remove(path);
        }
        if (FILE* f = fopen(path, "a")) { fprintf(f, "%s\n", step); fclose(f); }
        LOGI("%s", step);
    }
#define TRACE_ONCE(step) do { static bool done = false; if (!done) { done = true; Trace(step); } } while (0)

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

    bool Enemy(const Target& t) { return !cfg.teamCheck || t.team != localTeam; }

    // game thread, after the cameras have moved
    bool Sample(void* player, void* camera, Vector3 eye, float aspect, Target& t) {
        void* biped = Ptr(player, oBiped);
        if (!biped) return false;
        t.team = *(uint8_t*)((uintptr_t)player + oTeam);
        t.fromCenter = 1e9f;
        for (int i = 0; i < Esp::kBones; i++) {
            if (!cfg.skeleton && i > 2 && i != 12 && i != 15) continue;
            void* bone = Ptr(biped, oBone[i]);
            Vector3 world, view;
            if (!bone || !Value(mPosition, bone, world)) return false;
            if (i < 3) t.aim[i] = world;
            if (i == 0) t.draw.distance = Length(Sub(world, eye));
            // viewport coords are 0..1 with a bottom-left origin, independent of render scale
            if (!Value(mToViewport, camera, view, &world) || view.z <= 0) continue;
            t.draw.bone[i] = { view.x, 1.0f - view.y, true };
            if (i == kAimBones[cfg.aimBone]) t.fromCenter = hypotf((view.x - 0.5f) * aspect, view.y - 0.5f);
        }
        return true;
    }

    int BestTarget(const std::vector<Target>& list) {
        int best = -1;
        float radius = cfg.fov;
        for (size_t i = 0; i < list.size(); i++)
            if (Enemy(list[i]) && list[i].fromCenter <= radius) { radius = list[i].fromCenter; best = (int)i; }
        return best;
    }

    void WeaponMods() {
        static std::map<void*, std::pair<short, short>> ammo;
        static std::map<void*, Vector3> recoil;                     // original values
        void* weaponry = Ptr(localPlayer, oWeaponry);
        void* gun = weaponry ? Ptr(weaponry, oWeapon) : nullptr;
        ammoLeft = -1;
        if (!gun || !IsA(gunClass, ClassOf(gun))) return;           // knife, grenade
        ammoLeft = *(short*)((uintptr_t)gun + oMagazine);
        if (cfg.infAmmo) {
            short& magazine = *(short*)((uintptr_t)gun + oMagazine);
            short& reserve = *(short*)((uintptr_t)gun + oReserve);
            auto& top = ammo[gun];
            if (magazine > top.first) top.first = magazine;
            if (reserve > top.second) top.second = reserve;
            magazine = top.first;
            reserve = top.second;
        }
        void* params = Ptr(gun, oParams);
        void* r = params ? Ptr(params, oRecoil) : nullptr;
        if (!r) return;
        float* values[3] = { (float*)((uintptr_t)r + oHorizontal), (float*)((uintptr_t)r + oVertical), (float*)((uintptr_t)r + oKick) };
        auto saved = recoil.find(r);
        if (cfg.noRecoil) {
            if (saved == recoil.end()) recoil[r] = { *values[0], *values[1], *values[2] };
            for (float* v : values) *v = 0.0f;
        } else if (saved != recoil.end()) {
            *values[0] = saved->second.x; *values[1] = saved->second.y; *values[2] = saved->second.z;
            recoil.erase(saved);
        }
    }

    // PlayerManager knows who we are
    void* ManagerLocal() {
        static uint32_t next = 0;
        if (!mFind || !tManager) return nullptr;
        if (NowMs() >= next) {
            next = NowMs() + 1000;
            struct Array { void* klass; void* monitor; void* bounds; size_t length; void* items[1]; };
            Array* all = (Array*)Call(mFind, nullptr, tManager);
            manager = all && all->length ? all->items[0] : nullptr;
        }
        return manager ? Ptr(manager, oLocal) : nullptr;
    }

    // bhop speed limits live in PlayerTranslationParametersR, originals are restored when off
    size_t oTranslation, oLimit[3];
    void SpeedParams(void* movement) {
        static void* patched = nullptr;
        static float saved[3];
        void* data = oTranslation ? Ptr(movement, oTranslation) : nullptr;
        if (!data) return;
        float* v[3];
        for (int i = 0; i < 3; i++) v[i] = (float*)((uintptr_t)data + oLimit[i]);
        if (cfg.bhop) {
            if (patched != data) { patched = data; for (int i = 0; i < 3; i++) saved[i] = *v[i]; }
            *v[0] = cfg.bhopSpeed;                        // BunnyJumpMaxSpeed
            *v[1] = cfg.bhopSpeed;                        // BhopMaxSpeed
            *v[2] = cfg.bhopSpeed * 0.1f;                 // BhopSpeedStep
        } else if (patched == data) {
            for (int i = 0; i < 3; i++) *v[i] = saved[i];
            patched = nullptr;
        }
    }

    // the game's own view switch; names are obfuscated, so the pair is picked in the menu
    void *mView[4][2], *mGetEuler, *mSetEuler;
    void ThirdPerson() {
        static void* player = nullptr;
        static bool applied = false;
        static int used = 0;
        if (player != localPlayer) { player = localPlayer; applied = false; }
        if (cfg.thirdPerson == applied) return;
        if (cfg.thirdPerson) used = cfg.tpsMethod;
        bool on = cfg.thirdPerson;
        if (used < 2) { if (void* m = mView[used][on ? 0 : 1]) Call(m, localPlayer); }
        else if (void* m = mView[used][0]) Call(m, localPlayer, &on);
        applied = on;
    }

    // turns the local model, the camera stays where it is
    void AntiAim() {
        static void* model = nullptr;
        static Vector3 original;
        static float spin = 0;
        static bool flip = false;
        void* biped = Ptr(localPlayer, oBiped);
        void* transform = biped && mGetEuler && mSetEuler ? Call(mTransform, biped) : nullptr;
        if (!transform) return;
        if (!cfg.antiAim) {
            if (model == transform) { Call(mSetEuler, transform, &original); model = nullptr; }
            return;
        }
        if (model != transform) {
            if (!Value(mGetEuler, transform, original)) return;
            model = transform;
        }
        flip = !flip;
        spin = fmodf(spin + 25.0f, 360.0f);
        Vector3 euler = original;
        euler.y += cfg.aaMode == 0 ? 180.0f : cfg.aaMode == 1 ? (flip ? 90.0f : -90.0f) : spin;
        Call(mSetEuler, transform, &euler);
    }

    void (*old_Input)(void*, void*, float, float, void*);
    void hook_Input(void* self, void* input, float a, float b, void* method) {
        if (input && localPlayer && Ptr(localPlayer, oMovement) == self) {
            inputs++;
            flagA = *(bool*)((uintptr_t)input + oInputA);
            flagB = *(bool*)((uintptr_t)input + oInputB);
            bool held = cfg.swapJumpFlag ? flagB : flagA;
            if (held && !jumpHeld) jumpPress = true;
            jumpHeld = held;
            SpeedParams(self);
        }
        old_Input(self, input, a, b, method);
    }

    void (*old_Frame)(void*);
    void hook_Frame(void* method) {
        old_Frame(method);
        TRACE_ONCE("frame: enter");
        uint32_t now = NowMs();
        std::vector<Target> list;
        void* camera;
        Vector3 eye;
        int width = 0, height = 0;
        if (CameraPosition(camera, eye) && Value(mWidth, nullptr, width) && Value(mHeight, nullptr, height) && height > 0) {
            void* mine = ManagerLocal();
            float nearest = 1e9f;
            for (auto it = alive.begin(); it != alive.end();) {
                if (now - it->second > kStaleMs) { it = alive.erase(it); continue; }
                void* player = (it++)->first;
                if (player == mine || !Ptr(player, oBot)) {   // ourselves and humans are never stored
                    void* biped = Ptr(player, oBiped);
                    void* head = biped ? Ptr(biped, oBone[0]) : nullptr;
                    Vector3 pos;
                    float d = head && Value(mPosition, head, pos) ? Length(Sub(pos, eye)) : 1e8f;
                    // without the manager: the closest non-bot to the camera
                    if (player == mine || (!mine && d < nearest)) {
                        nearest = d;
                        localPlayer = player;
                        localSeen = now;
                        localTeam = *(uint8_t*)((uintptr_t)player + oTeam);
                    }
                    continue;
                }
                TRACE_ONCE("frame: first bot");
                Target t = {};
                if (Sample(player, camera, eye, (float)width / height, t)) list.push_back(t);
            }
        }
        if (localPlayer && now - localSeen > kStaleMs) localPlayer = nullptr;
        if (localPlayer && oWeaponry) { TRACE_ONCE("weapon: enter"); WeaponMods(); TRACE_ONCE("weapon: ok"); }
        if (localPlayer) { ThirdPerson(); AntiAim(); }
        int best = cfg.silent ? BestTarget(list) : -1;
        if (best >= 0) list[best].draw.target = true;
        std::lock_guard<std::mutex> g(lock);
        bots.swap(list);
        TRACE_ONCE("frame: ok");
        published = now;
    }

    void (*old_Update)(void*, void*);
    void hook_Update(void* self, void* method) {
        TRACE_ONCE("update: enter");
        old_Update(self, method);
        TRACE_ONCE("update: ok");
        alive[self] = NowMs();
    }

    // bhop and air jump: we own the vertical part of the local controller's motion while airborne
    int (*old_Move)(void*, Vector3, void*);
    int hook_Move(void* self, Vector3 motion, void* method) {
        static float vertical = 0.0f;
        static bool jumping = false;
        TRACE_ONCE("move: enter");
        static void* last = nullptr;
        void* movement = localPlayer ? Ptr(localPlayer, oMovement) : nullptr;
        if (movement && Ptr(movement, oController) == self) {
            bool grounded = false;
            float dt = 0.0f;
            Value(mGrounded, self, grounded);
            Value(mDeltaTime, nullptr, dt);
            moves++;
            if (last != self) { last = self; jumping = false; }
            bool air = cfg.airJump && jumpPress && !grounded;
            jumpPress = false;
            if (air || (cfg.bhop && jumpHeld && grounded && !(jumping && vertical > 0))) {
                vertical = cfg.jumpSpeed;
                jumping = true;
            } else if (jumping && grounded && vertical <= 0) jumping = false;
            if (jumping) {
                motion.y = vertical * dt;
                vertical -= cfg.gravity * dt;
            }
        }
        TRACE_ONCE("move: ok");
        return old_Move(self, motion, method);
    }

    void* (*old_Shot)(void*, int, Vector3, Vector3, void*);
    void* hook_Shot(void* self, int a, Vector3 origin, Vector3 aim, void* method) {
        seen++;
        TRACE_ONCE("shot: enter");
        void* camera;
        Vector3 eye;
        if (cfg.silent && CameraPosition(camera, eye) && Length(Sub(origin, eye)) < kLocalRadius) {
            Vector3 target;
            bool found = false;
            {
                std::lock_guard<std::mutex> g(lock);
                int best = NowMs() - published < kFrameMs ? BestTarget(bots) : -1;
                if (best >= 0) { target = bots[best].aim[cfg.aimBone]; found = true; }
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

    void Debug(char* out, int size) {
        snprintf(out, size, "local %s, move %d, input %d (%d %d), ammo %d",
                 localPlayer ? "yes" : "no", moves, inputs, flagA, flagB, ammoLeft);
    }

    std::vector<Bot> Snapshot() {
        std::vector<Bot> out;
        std::lock_guard<std::mutex> g(lock);
        if (NowMs() - published < kFrameMs)
            for (const Target& t : bots)
                if (Enemy(t)) out.push_back(t.draw);
        return out;
    }

    void Install() {
        Trace("install: start");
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
        API(classOf, "il2cpp_object_get_class", void*, void*)
        API(isA, "il2cpp_class_is_assignable_from", bool, void*, void*)
#undef API
        Invoke = invoke;
        ClassOf = classOf;
        IsA = isA;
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
        mToViewport    = method(camera, "WorldToViewportPoint", 1);
        mTransform     = method(component, "get_transform", 0);
        mPosition      = method(transform, "get_position", 0);
        mWidth         = method(screen, "get_width", 0);
        mHeight        = method(screen, "get_height", 0);
        void* update   = method(player, "Update", 0);
        if (!mMainCamera || !mToViewport || !mTransform || !mPosition || !mWidth || !mHeight || !update) {
            state = "method not found"; return;
        }
        void* canvas = klass("Canvas");
        void* frame = canvas ? method(canvas, "SendWillRenderCanvases", 0) : nullptr;
        if (!frame) { state = "frame method not found"; return; }
        Trace("install: hooking update and frame");
        DobbyHook(*(void**)update, (void*)hook_Update, (void**)&old_Update);
        DobbyHook(*(void**)frame, (void*)hook_Frame, (void**)&old_Frame);
        state = "esp ready";

        // movement and weapon mods, optional: esp keeps working if a name is off
        void* manage = klass("PlayerManager");
        void* object = klass("Object");
        auto getMethods = (void* (*)(void*, void**))sym("il2cpp_class_get_methods");
        auto methodName = (const char* (*)(void*))sym("il2cpp_method_get_name");
        auto paramCount = (uint32_t (*)(void*))sym("il2cpp_method_get_param_count");
        auto paramType = (void* (*)(void*, uint32_t))sym("il2cpp_method_get_param");
        auto typeName = (char* (*)(void*))sym("il2cpp_type_get_name");
        auto classType = (void* (*)(void*))sym("il2cpp_class_get_type");
        auto typeObject = (void* (*)(void*))sym("il2cpp_type_get_object");
        if (manage && object && getMethods && methodName && paramCount && paramType && typeName && classType && typeObject &&
            off(manage, "<cflj>k__BackingField", oLocal)) {
            void* it = nullptr;
            while (void* m = getMethods(object, &it))
                if (!strcmp(methodName(m), "FindObjectsOfType") && paramCount(m) == 1 &&
                    strstr(typeName(paramType(m, 0)), "System.Type")) mFind = m;
            tManager = typeObject(classType(manage));
        }
        void* weaponry = klass("WeaponryController");
        void* weapon = klass("GunController");
        void* params = klass("GunParameters");
        void* recoil = klass("RecoilParameters");
        void* movement = klass("MovementController");
        void* controller = klass("CharacterController");
        void* time = klass("Time");
        if (weaponry && weapon && params && recoil &&
            off(player, "<cfja>k__BackingField", oWeaponry) && off(weaponry, "<cfoc>k__BackingField", oWeapon) &&
            off(weapon, "cluj", oMagazine) && off(weapon, "cluk", oReserve) && off(weapon, "<clvn>k__BackingField", oParams) &&
            off(params, "_recoilParameters", oRecoil) && off(recoil, "horizontalRange", oHorizontal) &&
            off(recoil, "verticalRange", oVertical) && off(recoil, "cameraDeviationCoeff", oKick)) gunClass = weapon;
        else oWeaponry = 0;
        void* move = controller ? method(controller, "Move", 1) : nullptr;
        mGrounded = controller ? method(controller, "get_isGrounded", 0) : nullptr;
        mDeltaTime = time ? method(time, "get_deltaTime", 0) : nullptr;
        if (move && mGrounded && mDeltaTime && movement && off(player, "<cfjc>k__BackingField", oMovement) &&
            off(movement, "<cfwr>k__BackingField", oController)) { Trace("install: hooking move"); DobbyHook(*(void**)move, (void*)hook_Move, (void**)&old_Move); }
        else { state = "movement not found"; }
        const char* limits[3] = { "<BunnyJumpMaxSpeed>k__BackingField", "<BhopMaxSpeed>k__BackingField", "<BhopSpeedStep>k__BackingField" };
        void* data = klass("PlayerTranslationParametersR");
        size_t found = 0;
        if (data && movement && off(data, limits[0], oLimit[0]) && off(data, limits[1], oLimit[1]) &&
            off(data, limits[2], oLimit[2]) && off(movement, "cfvn", found)) oTranslation = found;
        const char* views[4][2] = { { "obz", "oca" }, { "ocd", "oce" }, { "occ", nullptr }, { "oci", nullptr } };
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 2; j++)
                mView[i][j] = views[i][j] ? method(player, views[i][j], i < 2 ? 0 : 1) : nullptr;
        mGetEuler = method(transform, "get_localEulerAngles", 0);
        mSetEuler = method(transform, "set_localEulerAngles", 1);
        void* command = klass("bau");                    // movement input: two buttons
        void* input = movement ? method(movement, "nym", 3) : nullptr;
        if (input && command && off(command, "cfwy", oInputA) && off(command, "cfwz", oInputB))
            DobbyHook(*(void**)input, (void*)hook_Input, (void**)&old_Input);
        else { state = "input not found"; }

        void* gun = klass("GunController");
        void* shot = gun ? method(gun, kShotMethod, 3) : nullptr;
        if (!shot) { state = "shot method not found"; return; }
        Trace("install: hooking shot");
        DobbyHook(*(void**)shot, (void*)hook_Shot, (void**)&old_Shot);
        if (!oWeaponry) state = "weapon fields not found";
        else if (old_Input && old_Move) state = "ready";
        Trace(state);
    }
}
