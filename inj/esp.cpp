// Bot-only ESP and silent aim (both see only players that own a BotPlayerController) plus local player mods.
// Resolved by name through the il2cpp API; the few RVAs below are verified against the binary before use.
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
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

    // dump 2.07F1
    constexpr uintptr_t kRvaSetTps = 0x42B9440;     // PlayerController.SetTPSView()
    constexpr uintptr_t kRvaSetFps = 0x42BA1A8;     // PlayerController.SetFPSView()
    constexpr uintptr_t kRvaBotAimRet = 0x4223818;  // dhs.bfgo: LR after bl Transform.get_position
    constexpr size_t kOffTpsMask = 0x68;            // PlayerController: tps collision mask
    constexpr size_t kOffRoot = 0xA0;               // PlayerController: root Transform
    constexpr size_t kOffBipedMap = 0x120;          // PlayerController: BipedMap read by bot aim
    constexpr size_t kOffHitDistance = 0x1C;        // RaycastHit.m_Distance
    constexpr uint32_t kReapplyMs = 500;            // not more often than this after the game drops tps
    constexpr float kWallGap = 0.30f;
    constexpr uintptr_t kRvaShot = 0x40A78B4;       // GunController.xqw: tells whether the binary matches the dump
    constexpr uintptr_t kRvaCastChn = 0x48A2050;    // HitCaster.xnt<chn>(from, to, range, chn, shooter)
    constexpr uintptr_t kRvaCastChs = 0x48A35BC;    // HitCaster.xnt<chs>(from, to, range, chs, shooter)
    constexpr uintptr_t kRvaCastShort = 0x48A0728;  // HitCaster.xns<chn>(from, to, chn, shooter)
    constexpr int kWallPower = 10000;               // penetration power while our shot is processed
    constexpr size_t kOffRecoilMult = 0x180;        // GunController
    constexpr size_t kOffAccMult = 0x18C;           // GunController
    constexpr size_t kOffAccAccum = 0x160;          // GunController
    constexpr size_t kOffBbbTransform = 0x18;       // bbb: rig Transform
    constexpr float kCamSmooth = 0.35f;
    // order matters: menu.cpp links these by index
    constexpr const char* kBoneNames[Esp::kBones] = {
        "Head", "Neck", "Spine1", "Hip",
        "LeftUpperarm", "LeftForearm", "LeftHand", "RightUpperarm", "RightForearm", "RightHand",
        "LeftUpLeg", "LeftLeg", "LeftFoot", "RightUpLeg", "RightLeg", "RightFoot" };
    // the rest of the rig: bot aim may pick these too
    constexpr const char* kExtraBones[] = { "Spine", "Spine2", "LeftShoulder", "RightShoulder", "LeftToeBase", "RightToeBase" };
    constexpr int kExtra = sizeof(kExtraBones) / sizeof(kExtraBones[0]);

    struct Vector3 { float x, y, z; };
    Vector3 Sub(Vector3 a, Vector3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    float Length(Vector3 v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }

    struct Target { Esp::Bot draw; Vector3 head; Vector3 aim[3]; float fromCenter; int team; };

    void* (*Invoke)(void*, void*, void**, void**);
    void *mMainCamera, *mToViewport, *mPosition, *mTransform, *mWidth, *mHeight, *mGrounded, *mDeltaTime;
    void* (*ClassOf)(void*);
    bool (*IsA)(void*, void*);
    void* gunClass;
    size_t oWeaponry, oWeapon, oParams, oRecoil, oHorizontal, oVertical, oKick, oMovement, oController;
    size_t oHolder, oTeam2, oBot, oTeam, oBiped, oBone[Esp::kBones];

    std::mutex lock;
    std::vector<Target> bots;                        // rebuilt every frame
    uint32_t published = 0;
    std::map<void*, uint32_t> alive;                 // game thread only
    void* localPlayer = nullptr;
    std::atomic<int> localTeam{-1}, seen{0}, redirected{0};
    bool jumpHeld = false, flagA = false, flagB = false;
    int moves = 0, inputs = 0, guns = 0;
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

    // two team fields in PlayerController: the second one is used when the first is empty
    int Team(void* player) {
        int team = *(uint8_t*)((uintptr_t)player + oTeam);
        return team ? team : *(uint8_t*)((uintptr_t)player + oTeam2);
    }

    bool Enemy(const Target& t) { return !cfg.teamCheck || t.team != localTeam; }

    // game thread, after the cameras have moved
    bool Sample(void* player, void* camera, Vector3 eye, float aspect, Target& t) {
        void* biped = Ptr(player, oBiped);
        if (!biped) return false;
        t.team = Team(player);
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

    size_t gunSize = 0;

    void* LocalGun() {
        if (!localPlayer || !oWeaponry) return nullptr;
        void* weaponry = Ptr(localPlayer, oWeaponry);
        void* gun = weaponry ? Ptr(weaponry, oWeapon) : nullptr;
        return gun && IsA(gunClass, ClassOf(gun)) ? gun : nullptr;
    }

    // zero a float while the toggle is on, put the original back when it goes off
    void Zero(std::map<void*, float>& saved, void* gun, size_t offset, bool on) {
        float* v = (float*)((uintptr_t)gun + offset);
        auto it = saved.find(gun);
        if (on) {
            if (it == saved.end()) saved[gun] = *v;
            *v = 0.0f;
        } else if (it != saved.end()) { *v = it->second; saved.erase(it); }
    }

    // ---- infinite ammo: GunController keeps two shorts behind xqa/xqb and xqc/xqd (magazine, reserve) ----
    void *mAmmoGet[2], *mAmmoSet[2];
    std::map<void*, int> ammoTop[2];                 // highest value seen per gun

    void KeepAmmo() {
        void* gun = LocalGun();
        if (!gun || !cfg.infAmmo) return;
        for (int i = 0; i < 2; i++) {
            short value = 0;
            if (!mAmmoGet[i] || !mAmmoSet[i] || !Value(mAmmoGet[i], gun, value)) continue;
            int& top = ammoTop[i][gun];
            if (value > top) top = value;
            else if (value < top) { short full = (short)top; Call(mAmmoSet[i], gun, &full); }
        }
    }

    void WeaponMods() {
        static std::map<void*, Vector3> recoil;                     // original values
        static std::map<void*, float> kick, spread;
        void* weaponry = Ptr(localPlayer, oWeaponry);
        void* gun = weaponry ? Ptr(weaponry, oWeapon) : nullptr;
        if (!gun || !IsA(gunClass, ClassOf(gun))) return;           // knife, grenade
        guns++;
        if (gunSize > kOffRecoilMult + 16) {
            Zero(kick, gun, kOffRecoilMult, cfg.noRecoil);
            Zero(spread, gun, kOffAccMult, cfg.noSpread);
            if (cfg.noSpread) *(float*)((uintptr_t)gun + kOffAccAccum) = 0.0f;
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

    void *mSetPosition, *mForward, *mRight, *mGetEuler, *mSetEuler, *mLinecast;
    void (*SetTps)(void*, void*);
    void (*SetFps)(void*, void*);
    uintptr_t il2cppBase = 0;
    size_t oExtra[kExtra];
    size_t playerSize = 0, oViewState = 0;           // 1 = fps, 2 = tps

    // find the view state field without an offset: the int that follows fps/tps switches as 1,2,1,2
    void FindViewState(void* player) {
        size_t size = playerSize < 0x800 ? playerSize : 0x800;
        if (size <= 0x10) return;
        std::vector<int> shot[4];
        for (int i = 0; i < 4; i++) {
            (i % 2 ? SetTps : SetFps)(player, nullptr);      // ends in tps
            shot[i].assign((int*)player, (int*)player + size / 4);
        }
        for (size_t i = 4; i < size / 4; i++)
            if (shot[0][i] == 1 && shot[1][i] == 2 && shot[2][i] == 1 && shot[3][i] == 2) {
                oViewState = i * 4;
                char line[48];
                snprintf(line, sizeof(line), "tps: view state at 0x%zx", oViewState);
                Trace(line);
                return;
            }
    }

    // the game's own view switch, then our camera behind the shoulder
    void ThirdPerson() {
        static void* player = nullptr;
        static bool applied = false, smoothing = false;
        static float eyeHeight = -1;
        static uint32_t appliedAt = 0;
        static Vector3 smooth;
        if (player != localPlayer) { player = localPlayer; applied = smoothing = false; eyeHeight = -1; }   // respawn, new match
        if (!localPlayer || !SetTps || !SetFps) return;
        if (!cfg.thirdPerson) {
            if (applied) { SetFps(localPlayer, nullptr); applied = smoothing = false; eyeHeight = -1; }
            return;
        }
        // the game goes back to fps on death/respawn, often on the same player object
        bool lost = applied && oViewState && *(int*)((uintptr_t)localPlayer + oViewState) == 1 &&
                    NowMs() - appliedAt > kReapplyMs;
        if (!applied || lost) {
            if (!oViewState) FindViewState(localPlayer);
            SetTps(localPlayer, nullptr);
            applied = true;
            appliedAt = NowMs();
            smoothing = false;
            eyeHeight = -1;
        }

        void* camera = Call(mMainCamera, nullptr);
        void* cam = camera ? Call(mTransform, camera) : nullptr;
        void* root = Ptr(localPlayer, kOffRoot);
        Vector3 base, forward;
        if (!cam || !root || !Value(mPosition, root, base) || !Value(mForward, cam, forward)) return;

        // pivot = root + smoothed eye height, so the animation doesn't shake the camera
        float height = 1.55f;
        void* biped = Ptr(localPlayer, oBiped);
        void* head = biped ? Ptr(biped, oBone[0]) : nullptr;
        Vector3 h;
        if (head && Value(mPosition, head, h) && h.y - base.y > 0.3f && h.y - base.y < 3.0f) height = h.y - base.y;
        eyeHeight = eyeHeight < 0 ? height : eyeHeight + (height - eyeHeight) * 0.18f;
        Vector3 pivot = { base.x, base.y + eyeHeight, base.z };

        float dist = cfg.tpsDistance;
        int mask = *(int*)((uintptr_t)localPlayer + kOffTpsMask);
        if (cfg.tpsWalls && mLinecast && mask) {
            Vector3 end = { pivot.x - forward.x * dist, pivot.y - forward.y * dist, pivot.z - forward.z * dist };
            alignas(16) uint8_t hit[0x40] = {};
            void* args[4] = { &pivot, &end, hit, &mask };
            void* exc = nullptr;
            void* boxed = Invoke(mLinecast, nullptr, args, &exc);
            if (!exc && boxed && *(bool*)((char*)boxed + 0x10)) {
                float d = *(float*)(hit + kOffHitDistance);
                if (d > 0 && d < dist) dist = fmaxf(d - kWallGap, 0.25f);
            }
        }
        Vector3 pos = { pivot.x - forward.x * dist, pivot.y - forward.y * dist, pivot.z - forward.z * dist };
        if (smoothing && Length(Sub(pos, smooth)) < 3.0f)      // teleport / respawn snaps
            pos = { smooth.x + (pos.x - smooth.x) * kCamSmooth, smooth.y + (pos.y - smooth.y) * kCamSmooth,
                    smooth.z + (pos.z - smooth.z) * kCamSmooth };
        smooth = pos;
        smoothing = true;
        Call(mSetPosition, cam, &pos);
    }

    // ---- anti aim (bots only): bot aim reads a rotated copy of our bones, hitboxes stay ----
    float aaYaw = 0;                                 // current fake offset, degrees
    float aaShown = 0;                               // yaw physically applied to the visible model
    std::atomic<int> botReads{0}, spoofed{0};

    void AntiAim() {
        static void* model = nullptr;
        static void* owner = nullptr;
        static Vector3 original;
        if (owner != localPlayer) { owner = localPlayer; model = nullptr; aaShown = 0; }
        uint32_t now = NowMs();
        if (!cfg.antiAim) aaYaw = 0;
        else if (cfg.aaMode == 0) aaYaw = cfg.aaAngle;
        else if (cfg.aaMode == 1) aaYaw = (now / 80) & 1 ? cfg.aaAngle : -cfg.aaAngle;
        else aaYaw = fmodf(now * 0.001f * cfg.aaSpin, 360.0f);
        if (!localPlayer) return;

        // visible model turns only in third person, in first person the biped is the arms
        void* biped = Ptr(localPlayer, oBiped);
        void* transform = biped && mGetEuler && mSetEuler ? Call(mTransform, biped) : nullptr;
        if (!transform) return;
        if (!cfg.antiAim || !cfg.aaVisual || !cfg.thirdPerson) {
            if (model == transform) Call(mSetEuler, transform, &original);
            model = nullptr;
            aaShown = 0;
            return;
        }
        if (model != transform) {
            if (!Value(mGetEuler, transform, original)) return;
            model = transform;
        }
        Vector3 euler = original;
        euler.y += aaYaw;
        Call(mSetEuler, transform, &euler);
        aaShown = aaYaw;
    }

    // Rodrigues, axis is unit length
    Vector3 Rotate(Vector3 v, Vector3 k, float degrees) {
        float r = degrees * 0.0174532925f, c = cosf(r), s = sinf(r);
        float dot = (k.x * v.x + k.y * v.y + k.z * v.z) * (1 - c);
        return { v.x * c + (k.y * v.z - k.z * v.y) * s + k.x * dot,
                 v.y * c + (k.z * v.x - k.x * v.z) * s + k.y * dot,
                 v.z * c + (k.x * v.y - k.y * v.x) * s + k.z * dot };
    }

    Vector3 (*old_Position)(void*, void*);
    Vector3 hook_Position(void* self, void* method) {
        uintptr_t caller = (uintptr_t)__builtin_return_address(0);
        Vector3 real = old_Position(self, method);
        if (caller != il2cppBase + kRvaBotAimRet) return real;     // hit registration, esp, everything else
        botReads++;
        if (!cfg.antiAim || !localPlayer || !self) return real;
        void* map = Ptr(localPlayer, kOffBipedMap);
        if (!map) return real;
        bool ours = false;
        for (int i = 0; i < Esp::kBones && !ours; i++) ours = Ptr(map, oBone[i]) == self;
        for (int i = 0; i < kExtra && !ours; i++) ours = oExtra[i] && Ptr(map, oExtra[i]) == self;
        if (!ours) return real;
        void* hip = Ptr(map, oBone[3]);
        void* root = Ptr(localPlayer, kOffRoot);
        if (!hip || !root) return real;
        Vector3 pivot = old_Position(hip, nullptr), right;
        if (!Value(mRight, root, right)) return real;
        // model already turned: hitboxes moved with it, so bots get the unturned body
        float yaw = aaShown != 0 ? -aaShown : aaYaw;
        Vector3 local = Rotate(Sub(real, pivot), right, cfg.aaPitch);      // lean: yaw alone barely moves the head
        local = Rotate(local, { 0, 1, 0 }, yaw);
        spoofed++;
        return { pivot.x + local.x, pivot.y + local.y, pivot.z + local.z };
    }

    // true if `rva` is the body of a parameterless method of this class (guards against a game update)
    void* MethodAt(void* klass, uintptr_t rva, void* (*getMethods)(void*, void**), uint32_t (*paramCount)(void*)) {
        void* it = nullptr;
        while (void* m = getMethods(klass, &it))
            if (*(uintptr_t*)m == il2cppBase + rva && paramCount(m) == 0) return (void*)(il2cppBase + rva);
        return nullptr;
    }

    // the bot aim call site must still be `bl Transform.get_position`
    bool BotAimSite(void* target) {
        uintptr_t at = il2cppBase + kRvaBotAimRet - 4;
        uint32_t insn = *(uint32_t*)at;
        if ((insn >> 26) != 0x25) return false;
        int64_t imm = (int64_t)((uint64_t)(insn & 0x03FFFFFF) << 38) >> 38;
        return at + imm * 4 == (uintptr_t)target;
    }

    // ---- air strafe: extra acceleration along the view inside the game's air physics ----
    int airTicks = 0;

    size_t oMover = 0;

    bool LocalMover(void* self) {
        void* movement = localPlayer && oMovement ? Ptr(localPlayer, oMovement) : nullptr;
        return movement && oMover && Ptr(movement, oMover) == self;
    }

    void* (*old_Air)(void*, float*, float, float, float, bool, float, void*);
    void* hook_Air(void* self, float* vel, float wx, float wy, float wz, bool grounded, float dt, void* method) {
        void* result = old_Air(self, vel, wx, wy, wz, grounded, dt, method);
        bool wanted = cfg.airStrafe || (cfg.bhop && jumpHeld);
        float length = sqrtf(wx * wx + wz * wz);
        if (!wanted || grounded || !vel || !(dt > 0 && dt < 0.2f) || !(length > 1e-6f) || !LocalMover(self)) return result;
        void* transform = Ptr(self, kOffBbbTransform);
        Vector3 right, forward;
        if (!transform || !Value(mRight, transform, right) || !Value(mForward, transform, forward)) return result;
        float x = (right.x * wx + forward.x * wz) / length, z = (right.z * wx + forward.z * wz) / length;
        float add = cfg.strafeSpeed - (vel[0] * x + vel[2] * z);    // room left along the wish direction
        if (!(add > 0.01f)) return result;
        float step = fminf(cfg.strafeAccel * 100.0f * dt, add);
        vel[0] += x * step;
        vel[2] += z * step;
        airTicks++;
        return result;
    }

#include "chams.inl"
#include "world.inl"

    // the game's own cheat flag, WeaponCheatParameters.bcha(): 12 bytes, too short to hook, so patched in place
    uint32_t* wallFlag = nullptr;
    void SetWallFlag(bool on) {
        static uint32_t original[2];
        static bool patched = false;
        if (!wallFlag || on == patched) return;
        uintptr_t page = (uintptr_t)wallFlag & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1);
        size_t length = (uintptr_t)(wallFlag + 2) - page;
        if (mprotect((void*)page, length, PROT_READ | PROT_WRITE | PROT_EXEC)) return;
        if (on) {
            memcpy(original, wallFlag, sizeof(original));
            wallFlag[0] = 0x52800020;                // mov w0, #1
            wallFlag[1] = 0xD65F03C0;                // ret
        } else memcpy(wallFlag, original, sizeof(original));
        __builtin___clear_cache((char*)wallFlag, (char*)(wallFlag + 2));
        mprotect((void*)page, length, PROT_READ | PROT_EXEC);
        patched = on;
    }

    template <class Sym, class Klass>
    void WorldInstall(Sym sym, Klass klass, void* (*method)(void*, const char*, int)) {
        if (void* camera = klass("Camera")) {
            wa.getFov = method(camera, "get_fieldOfView", 0);    wa.setFov = method(camera, "set_fieldOfView", 1);
            wa.getFlags = method(camera, "get_clearFlags", 0);   wa.setFlags = method(camera, "set_clearFlags", 1);
            wa.getBack = method(camera, "get_backgroundColor", 0); wa.setBack = method(camera, "set_backgroundColor", 1);
        }
        auto resolve = (void* (*)(const char*))sym("il2cpp_resolve_icall");
        if (!resolve) return;
#define ICALL(field, name) wa.field = (decltype(wa.field))resolve("UnityEngine.RenderSettings::" name)
        ICALL(getFog, "get_fog");                       ICALL(setFog, "set_fog");
        ICALL(getFogMode, "get_fogMode");               ICALL(setFogMode, "set_fogMode");
        ICALL(getFogStart, "get_fogStartDistance");     ICALL(setFogStart, "set_fogStartDistance");
        ICALL(getFogEnd, "get_fogEndDistance");         ICALL(setFogEnd, "set_fogEndDistance");
        ICALL(getFogColor, "get_fogColor_Injected");    ICALL(setFogColor, "set_fogColor_Injected");
        ICALL(getAmbient, "get_ambientLight_Injected"); ICALL(setAmbient, "set_ambientLight_Injected");
#undef ICALL
    }

    // il2cpp exports and Unity methods for chams
    template <class Sym, class Klass>
    void ChamsInstall(Sym sym, Klass klass, void* (*method)(void*, const char*, int), void* (*classType)(void*),
                      void* (*typeObject)(void*)) {
        auto getMethods = (void* (*)(void*, void**))sym("il2cpp_class_get_methods");
        auto methodName = (const char* (*)(void*))sym("il2cpp_method_get_name");
        auto paramCount = (uint32_t (*)(void*))sym("il2cpp_method_get_param_count");
        auto paramType = (void* (*)(void*, uint32_t))sym("il2cpp_method_get_param");
        auto typeName = (char* (*)(void*))sym("il2cpp_type_get_name");
        ca.newObject = (void* (*)(void*))sym("il2cpp_object_new");
        ca.newArray = (void* (*)(void*, uintptr_t))sym("il2cpp_array_new");
        ca.newString = (void* (*)(const char*))sym("il2cpp_string_new");
        ca.pin = (uintptr_t (*)(void*, bool))sym("il2cpp_gchandle_new");
        ca.unpin = (void (*)(uintptr_t))sym("il2cpp_gchandle_free");
        chamsTarget = (void* (*)(uintptr_t))sym("il2cpp_gchandle_get_target");

        ca.missing[0] = 0;
        auto need = [&](bool ok, const char* what) {
            size_t n = strlen(ca.missing);
            if (!ok) snprintf(ca.missing + n, sizeof(ca.missing) - n, "%s ", what);
        };
        need(getMethods && methodName && paramCount && paramType && typeName && classType && typeObject, "reflection");
        need(ca.newObject && ca.newArray && ca.newString, "alloc");
        need(ca.pin && ca.unpin && chamsTarget, "gchandle");
        if (ca.missing[0]) return;

        // by name and parameter count, optionally by the type of the first parameter
        auto pick = [&](void* k, const char* name, uint32_t count, const char* first = nullptr) -> void* {
            void* it = nullptr;
            while (k) {
                void* m = getMethods(k, &it);
                if (!m) break;
                if (!strcmp(methodName(m), name) && paramCount(m) == count &&
                    (!first || strstr(typeName(paramType(m, 0)), first))) return m;
            }
            return nullptr;
        };
        void* material = klass("Material");
        void* shader = klass("Shader");
        void* renderer = klass("Renderer");
        void* skinned = klass("SkinnedMeshRenderer");
        void* mesh = klass("MeshRenderer");
        void* component = klass("Component");
        void* gameObject = klass("GameObject");
        void* object = klass("Object");
        need(material, "Material");
        need(shader, "Shader");
        need(renderer, "Renderer");
        need(skinned && mesh, "MeshRenderers");
        need(component, "Component");
        if (ca.missing[0]) return;

        ca.materialClass = material;
        ca.skinnedType = typeObject(classType(skinned));
        ca.meshType = typeObject(classType(mesh));
        ca.find = pick(shader, "Find", 1);
        ca.propertyId = pick(shader, "PropertyToID", 1);
        ca.ctor = pick(material, ".ctor", 1, "Shader");
        ca.createWithShader = pick(material, "CreateWithShader", 2);
        ca.setColor = pick(material, "SetColor", 2, "String");
        ca.setColorId = pick(material, "SetColorImpl", 2);
        ca.setInt = pick(material, "SetInt", 2, "String");
        ca.setFloat = pick(material, "SetFloat", 2, "String");
        ca.setFloatId = pick(material, "SetFloatImpl", 2);
        ca.getShared = pick(renderer, "get_sharedMaterials", 0);
        if (!ca.getShared) ca.getShared = pick(renderer, "GetSharedMaterialArray", 0);
        ca.setShared = pick(renderer, "set_sharedMaterials", 1);
        if (!ca.setShared) ca.setShared = pick(renderer, "SetMaterialArray", 1);
        ca.setArray = pick(renderer, "SetMaterialArray", 2);
        ca.getChildren = pick(component, "GetComponentsInChildren", 1, "System.Type");
        ca.getChildren2 = pick(component, "GetComponentsInChildren", 2, "System.Type");
        ca.gameObject = pick(component, "get_gameObject", 0);
        ca.componentsInternal = pick(gameObject, "GetComponentsInternal", 6);
        ca.destroy = pick(object, "Destroy", 1);
        ca.setFlags = pick(object, "set_hideFlags", 1);

        need(ca.find, "Shader.Find");
        need(ca.ctor || ca.createWithShader, "Material.ctor");
        need(ca.setColor || (ca.setColorId && ca.propertyId), "SetColor");
        need(ca.setInt || ca.setFloat || (ca.setFloatId && ca.propertyId), "SetFloat");
        need(ca.getShared, "getMaterials");
        need(ca.setShared || ca.setArray, "setMaterials");
        need(ca.getChildren || ca.getChildren2 || (ca.gameObject && ca.componentsInternal), "GetComponents");
        ca.ready = !ca.missing[0];
    }

    void (*old_Input)(void*, void*, float, float, void*);
    void hook_Input(void* self, void* input, float a, float b, void* method) {
        if (input && localPlayer && Ptr(localPlayer, oMovement) == self) {
            inputs++;
            flagA = *(bool*)((uintptr_t)input + oInputA);
            flagB = *(bool*)((uintptr_t)input + oInputB);
            bool held = cfg.swapJumpFlag ? flagB : flagA;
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
        if (localPlayer && (!alive.count(localPlayer) || now - alive[localPlayer] > kStaleMs)) localPlayer = nullptr;
        ThirdPerson();                              // move the camera first, esp projects from it
        AntiAim();
        WorldTick();
        SetWallFlag(cfg.wallShot);
        if (CameraPosition(camera, eye) && Value(mWidth, nullptr, width) && Value(mHeight, nullptr, height) && height > 0) {
            for (auto it = alive.begin(); it != alive.end();)
                if (now - it->second > kStaleMs) it = alive.erase(it); else ++it;

            // who is "me": PlayerManager, else whoever's camera holder sits at the camera.
            // the bot field alone is not enough, the local player must never end up in the list
            void* mine = ManagerLocal();
            void* nearPlayer = nullptr;
            float nearest = 0.7f;
            for (auto& it : alive) {
                void* holder = Ptr(it.first, oHolder);
                Vector3 pos;
                if (!holder || !Value(mPosition, holder, pos)) continue;
                float d = Length(Sub(pos, eye));
                if (d < nearest) { nearest = d; nearPlayer = it.first; }
            }
            if (mine && alive.count(mine)) localPlayer = mine;
            else if (nearPlayer && !cfg.thirdPerson) localPlayer = nearPlayer;
            else if (!alive.count(localPlayer)) localPlayer = nullptr;
            // respawn in third person: the camera may not be at our head, but we are the only non-bot
            if (!localPlayer) {
                void* human = nullptr;
                int humans = 0;
                for (auto& it : alive)
                    if (!Ptr(it.first, oBot)) { human = it.first; humans++; }
                if (humans == 1) localPlayer = human;
            }
            if (localPlayer) localTeam = Team(localPlayer);

            for (auto& it : alive) {
                void* player = it.first;
                if (player == localPlayer || !Ptr(player, oBot)) continue;   // me and humans
                TRACE_ONCE("frame: first bot");
                Target t = {};
                // a head inside the camera is our own body, whatever the detection says
                if (Sample(player, camera, eye, (float)width / height, t) && t.draw.distance > 0.4f) list.push_back(t);
            }
        }
        if (localPlayer && oWeaponry) { TRACE_ONCE("weapon: enter"); WeaponMods(); KeepAmmo(); TRACE_ONCE("weapon: ok"); }
        ChamsTick();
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
            if (cfg.bhop && jumpHeld && grounded && !(jumping && vertical > 0)) {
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

    // wall shot: GunParameters is shared by every gun of that type, so it is raised only around our own calls
    size_t oPenetration = 0;
    int wallShots = 0;
    int penOriginal = -1;

    // the hit cast: shows which values the game really uses, and lifts the power there too
    struct CastGun { void* damage; float a, b; int c, d; };  // HitCaster chn (no d) / chs
    struct CastHit { uint64_t raw[6]; };                     // HitCaster cho, returned through x8
    bool ownShot = false, dumpMatches = false;
    int casts[3] = {};
    CastGun lastCast = {};

    CastGun Boost(int which, const CastGun* gun) {
        CastGun copy = {};
        memcpy(&copy, gun, which == 1 ? sizeof(CastGun) : offsetof(CastGun, d));
        if (!ownShot) return copy;
        lastCast = copy;
        casts[which]++;
        if (cfg.wallShot && copy.c == penOriginal) copy.c = kWallPower;
        return copy;
    }

    typedef CastHit (*CastFn)(Vector3, Vector3, float, CastGun*, int, void*);
    CastFn old_Cast[2];
    template <int N>
    CastHit hook_Cast(Vector3 from, Vector3 to, float range, CastGun* gun, int shooter, void* method) {
        CastGun copy = Boost(N, gun);
        return old_Cast[N](from, to, range, &copy, shooter, method);
    }

    CastHit (*old_CastShort)(Vector3, Vector3, CastGun*, int, void*);
    CastHit hook_CastShort(Vector3 from, Vector3 to, CastGun* gun, int shooter, void* method) {
        CastGun copy = Boost(2, gun);
        return old_CastShort(from, to, &copy, shooter, method);
    }

    struct Penetration {
        int* field = nullptr;
        int saved = 0;
        explicit Penetration(void* gun) {
            if (!cfg.wallShot || !oPenetration || !gun || gun != LocalGun()) return;
            void* params = Ptr(gun, oParams);
            if (!params) return;
            field = (int*)((uintptr_t)params + oPenetration);
            saved = *field;
            penOriginal = saved;
            *field = kWallPower;
        }
        ~Penetration() { if (field) *field = saved; }
    };

    // the weapon's per-tick method: covers a hit cast made outside xqw
    void (*old_Fire)(void*, void*, float, float, void*);
    void hook_Fire(void* self, void* input, float a, float b, void* method) {
        Penetration pen(self);
        old_Fire(self, input, a, b, method);
    }

    void* (*old_Shot)(void*, int, Vector3, Vector3, void*);
    void* hook_Shot(void* self, int a, Vector3 origin, Vector3 aim, void* method) {
        seen++;
        TRACE_ONCE("shot: enter");
        void* camera;
        Vector3 eye;
        bool mine = false;
        if (cfg.silent && CameraPosition(camera, eye)) mine = Length(Sub(origin, eye)) < kLocalRadius;
        if (cfg.silent && !mine && cfg.thirdPerson && localPlayer) {     // camera is behind us, compare with the eye holder
            void* holder = Ptr(localPlayer, oHolder);
            Vector3 pos;
            mine = holder && Value(mPosition, holder, pos) && Length(Sub(origin, pos)) < kLocalRadius;
        }
        if (mine) {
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
        bool own = self && self == LocalGun();
        if (own) KeepAmmo();                        // remember the count before the first shot
        Penetration pen(self);
        if (pen.field) wallShots++;
        ownShot = own;
        void* result = old_Shot(self, a, origin, aim, method);
        ownShot = false;
        if (own) KeepAmmo();
        return result;
    }
}

namespace Esp {
    const char* Status() { return state; }
    int ShotsSeen() { return seen; }
    int ShotsRedirected() { return redirected; }

    void Debug(char* out, int size) {
        snprintf(out, size, "local %s, team %d, move %d, input %d (%d %d), gun %d",
                 localPlayer ? "yes" : "no", localTeam.load(), moves, inputs, flagA, flagB, guns);
    }

    void ViewDebug(char* out, int size) {
        snprintf(out, size, "tps %s (state 0x%zx), aa hook %s, bot reads %d, spoofed %d", SetTps && SetFps ? "ok" : "bad rva",
                 oViewState, old_Position ? "ok" : "off", botReads.load(), spoofed.load());
    }

    void ModsDebug(char* out, int size) {
        snprintf(out, size, "weapon %s, move %s, ammo %s, strafe %s %d", oWeaponry ? "ok" : "off",
                 old_Move && old_Input ? "ok" : "off", mAmmoSet[0] ? "ok" : "off", old_Air ? "ok" : "off", airTicks);
    }

    void ChamsDebug(char* out, int size) {
        if (!ca.ready) snprintf(out, size, "chams off, missing: %s", ca.missing);
        else snprintf(out, size, "chams ok, renderers %zu, errors %d", painted.size(), chamsErrors);
    }

    void WorldDebug(char* out, int size) {
        snprintf(out, size, "fov %s, sky %s, fog %s, light %s", wa.Fov() ? "ok" : "off", wa.Sky() ? "ok" : "off",
                 wa.Fog() ? "ok" : "off", wa.Ambient() ? "ok" : "off");
    }

    void WallDebug(char* out, int size) {
        snprintf(out, size, "power %s, flag %s, dump %s\nshots %d, casts %d/%d/%d\nvalues %.2f %.2f %d %d (was %d)",
                 oPenetration ? "ok" : "off", wallFlag ? "ok" : "off", dumpMatches ? "ok" : "differs",
                 wallShots, casts[0], casts[1], casts[2], lastCast.a, lastCast.b, lastCast.c, lastCast.d, penOriginal);
    }

    std::vector<Bot> Snapshot() {
        std::vector<Bot> out;
        std::lock_guard<std::mutex> g(lock);
        if (NowMs() - published < kFrameMs)
            for (const Target& t : bots)
                if (Enemy(t)) out.push_back(t.draw);
        return out;
    }

    void Install(uintptr_t base) {
        il2cppBase = base;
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
        // namespaces as listed in dump.cs
        const char* spaces[] = { "", "Chillow.StandChillow.Player", "Chillow.StandChillow.Player.Weaponry",
                                 "Chillow.StandChillow.Player.Movement", "Chillow.StandChillow.Player.Movement.Remastered",
                                 "Chillow.StandChillow.Inventory", "Chillow.StandChillow.Inventory.Gun",
                                 "Chillow.StandChillow.Game.Cheats", "UnityEngine" };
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
        if (!off(player, kBotField, oBot) || !off(player, kTeamField, oTeam) || !off(player, "<cfjs>k__BackingField", oTeam2) || !off(player, "_mainCameraHolder", oHolder) || !off(player, "_characterBiped", oBiped)) {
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
            off(weapon, "<clvn>k__BackingField", oParams) &&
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
        for (int i = 0; i < kExtra; i++) off(biped, kExtraBones[i], oExtra[i]);
        auto instanceSize = (int (*)(void*))sym("il2cpp_class_instance_size");
        if (instanceSize) {
            playerSize = instanceSize(player);
            if (gunClass) gunSize = instanceSize(gunClass);
        }
        mSetPosition = method(transform, "set_position", 1);
        mForward     = method(transform, "get_forward", 0);
        mRight       = method(transform, "get_right", 0);
        mGetEuler    = method(transform, "get_localEulerAngles", 0);
        mSetEuler    = method(transform, "set_localEulerAngles", 1);
        void* physics = klass("Physics");
        if (physics && getMethods && methodName && paramCount && paramType && typeName) {
            void* it = nullptr;                      // Linecast(Vector3, Vector3, out RaycastHit, int)
            while (void* m = getMethods(physics, &it))
                if (!strcmp(methodName(m), "Linecast") && paramCount(m) == 4 &&
                    strstr(typeName(paramType(m, 2)), "RaycastHit")) mLinecast = m;
        }
        if (getMethods && paramCount && mSetPosition && mForward) {
            SetTps = (void (*)(void*, void*))MethodAt(player, kRvaSetTps, getMethods, paramCount);
            SetFps = (void (*)(void*, void*))MethodAt(player, kRvaSetFps, getMethods, paramCount);
        }
        Trace(SetTps && SetFps ? "install: tps ok" : "install: tps rva mismatch");
        if (mRight && BotAimSite(*(void**)mPosition)) {
            Trace("install: hooking get_position");
            DobbyHook(*(void**)mPosition, (void*)hook_Position, (void**)&old_Position);
        } else Trace("install: bot aim rva mismatch");
        ChamsInstall(sym, klass, method, (void* (*)(void*))sym("il2cpp_class_get_type"),
                     (void* (*)(void*))sym("il2cpp_type_get_object"));
        Trace(ca.ready ? "install: chams ok" : ca.missing);
        const char* ammo[4] = { "xqa", "xqb", "xqc", "xqd" };    // get, set magazine; get, set reserve
        for (int i = 0; i < 4 && gunClass; i++)
            (i % 2 ? mAmmoSet : mAmmoGet)[i / 2] = method(gunClass, ammo[i], i % 2);
        WorldInstall(sym, klass, method);
        if (void* cheats = klass("WeaponCheatParameters"))
            if (void* getter = method(cheats, "bcha", 0)) {
                uint32_t* code = *(uint32_t**)getter;
                char line[96];
                snprintf(line, sizeof(line), "wallshot getter: %08x %08x %08x", code[0], code[1], code[2]);
                Trace(line);
                // ldrb wN, [x0, #0x14] ; ... ; ret
                if ((code[0] & ~0x1Fu) == 0x39405000u && (code[1] == 0xD65F03C0u || code[2] == 0xD65F03C0u)) wallFlag = code;
            }
        if (void* shooter = klass("GunController"))
            if (void* shot = method(shooter, "xqw", 3)) dumpMatches = *(uintptr_t*)shot == il2cppBase + kRvaShot;
        if (dumpMatches) {
            DobbyHook((void*)(il2cppBase + kRvaCastChn), (void*)hook_Cast<0>, (void**)&old_Cast[0]);
            DobbyHook((void*)(il2cppBase + kRvaCastChs), (void*)hook_Cast<1>, (void**)&old_Cast[1]);
            DobbyHook((void*)(il2cppBase + kRvaCastShort), (void*)hook_CastShort, (void**)&old_CastShort);
        }
        void* mover = klass("bbb");
        void* air = mover ? method(mover, "ovv", 4) : nullptr;
        if (air && movement && off(movement, "cfvo", oMover) && mRight && mForward) {
            Trace("install: hooking air physics");
            DobbyHook(*(void**)air, (void*)hook_Air, (void**)&old_Air);
        }
        void* command = klass("bau");                    // movement input: two buttons
        void* input = movement ? method(movement, "nym", 3) : nullptr;
        if (input && command && off(command, "cfwy", oInputA) && off(command, "cfwz", oInputB))
            DobbyHook(*(void**)input, (void*)hook_Input, (void**)&old_Input);
        else { state = "input not found"; }

        void* gun = klass("GunController");
        void* fire = gun ? method(gun, "wwe", 3) : nullptr;
        if (gunClass && params && off(params, "_penetrationPower", oPenetration) && fire)
            DobbyHook(*(void**)fire, (void*)hook_Fire, (void**)&old_Fire);
        void* shot = gun ? method(gun, kShotMethod, 3) : nullptr;
        if (!shot) { state = "shot method not found"; return; }
        Trace("install: hooking shot");
        DobbyHook(*(void**)shot, (void*)hook_Shot, (void**)&old_Shot);
        if (!oWeaponry) state = "weapon fields not found";
        else if (old_Input && old_Move) state = "ready";
        Trace(state);
    }
}
