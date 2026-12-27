// Chams: swaps the shared materials of renderers, originals are put back when off.
// Included inside the anonymous namespace of esp.cpp (uses Invoke, Call, Ptr, NowMs, alive, localPlayer).
// Everything is resolved by name, no offsets besides UnityEngine.Object.m_CachedPtr.
struct Il2Array { void* klass; void* monitor; void* bounds; size_t length; void* items[1]; };

constexpr uint32_t kChamsScanMs = 500;
enum { kChamsEnemy, kChamsHands, kChamsWeapon, kChamsGroups };

struct ChamsApi {
    void* (*newObject)(void*);
    void* (*newArray)(void*, uintptr_t);
    void* (*newString)(const char*);
    uintptr_t (*pin)(void*, bool);                   // uint32 or pointer depending on the Unity version
    void (*unpin)(uintptr_t);
    void *materialClass, *skinnedType, *meshType;
    void *find, *ctor, *createWithShader, *setColor, *setColorId, *setInt, *setFloat, *setFloatId, *propertyId;
    void *getShared, *setShared, *setArray, *getChildren, *getChildren2, *gameObject, *componentsInternal, *destroy, *setFlags;
    bool ready = false;
    char missing[128] = "not installed";
} ca;

struct Painted { uintptr_t self, original, replacement; void* material; bool wanted; };
std::map<void*, Painted> painted;
struct ChamsMaterial { uintptr_t handle = 0; void* object = nullptr; int key = -1; } chamsMat[kChamsGroups];
int chamsErrors = 0;

bool Alive(void* unityObject) { return unityObject && Ptr(unityObject, 0x10); }

void* Invoke2(void* method, void* obj, void* a, void* b = nullptr) {
    void* args[2] = { a, b };
    void* exc = nullptr;
    void* result = Invoke(method, obj, args, &exc);
    if (exc) chamsErrors++;
    return exc ? nullptr : result;
}

// every step below has a fallback: the build strips whatever the game itself never calls
int PropertyId(const char* name) {
    void* boxed = Invoke2(ca.propertyId, nullptr, ca.newString(name));
    return boxed ? *(int*)((char*)boxed + 0x10) : 0;
}
void SetInt(void* material, const char* name, int value) {
    float f = value;
    if (ca.setInt) Invoke2(ca.setInt, material, ca.newString(name), &value);
    else if (ca.setFloat) Invoke2(ca.setFloat, material, ca.newString(name), &f);
    else { int id = PropertyId(name); Invoke2(ca.setFloatId, material, &id, &f); }
}
void SetColor(void* material, float* color) {
    if (ca.setColor) Invoke2(ca.setColor, material, ca.newString("_Color"), color);
    else { int id = PropertyId("_Color"); Invoke2(ca.setColorId, material, &id, color); }
}
void SetShared(void* renderer, void* array) {
    if (ca.setShared) { Invoke2(ca.setShared, renderer, array); return; }
    int length = (int)((Il2Array*)array)->length;
    Invoke2(ca.setArray, renderer, array, &length);
}
void* Children(void* component, void* type) {
    bool no = false, yes = true;
    if (ca.getChildren) return Invoke2(ca.getChildren, component, type);
    if (ca.getChildren2) return Invoke2(ca.getChildren2, component, type, &no);
    void* object = Call(ca.gameObject, component);
    if (!object) return nullptr;
    void* args[6] = { type, &no, &yes, &no, &no, nullptr };
    void* exc = nullptr;
    void* result = Invoke(ca.componentsInternal, object, args, &exc);
    if (exc) chamsErrors++;
    return exc ? nullptr : result;
}

void* ChamsGetMaterial(int group) {
    ChamsMaterial& m = chamsMat[group];
    bool walls = group == kChamsEnemy && cfg.chamsWalls;
    int key = cfg.chamsStyle * 2 + walls;
    if (Alive(m.object) && m.key == key) return m.object;
    const char* name = cfg.chamsStyle == 1 ? "Legacy Shaders/Diffuse" : "Hidden/Internal-Colored";
    void* shader = Invoke2(ca.find, nullptr, ca.newString(name));
    if (!Alive(shader)) return nullptr;
    void* material = ca.newObject(ca.materialClass);
    uintptr_t handle = ca.pin(material, false);
    if (ca.ctor) Invoke2(ca.ctor, material, shader);
    else Invoke2(ca.createWithShader, nullptr, material, shader);
    if (!Alive(material)) { ca.unpin(handle); return nullptr; }
    int hide = 61;                                   // HideAndDontSave: survives scene loads
    if (ca.setFlags) Invoke2(ca.setFlags, material, &hide);
    if (cfg.chamsStyle != 1) {                       // 0 flat, 2 glass, 3 glow
        SetInt(material, "_SrcBlend", cfg.chamsStyle == 2 ? 5 : 1);
        SetInt(material, "_DstBlend", cfg.chamsStyle == 2 ? 10 : cfg.chamsStyle == 3 ? 1 : 0);
        SetInt(material, "_Cull", 2);
        SetInt(material, "_ZWrite", cfg.chamsStyle == 0 && !walls);
        SetInt(material, "_ZTest", walls ? 8 : 4);   // Always : LessEqual
    }
    // the old one is replaced on the renderers by the scan that follows
    if (ca.destroy && Alive(m.object)) Invoke2(ca.destroy, nullptr, m.object);
    if (m.handle) ca.unpin(m.handle);
    m = { handle, material, key };
    return material;
}

// reads an object back from its handle
void* (*chamsTarget)(uintptr_t) = nullptr;

void ChamsDrop(Painted& p, void* renderer) {
    void* original = chamsTarget(p.original);
    if (Alive(renderer) && original) SetShared(renderer, original);
    ca.unpin(p.self); ca.unpin(p.original); ca.unpin(p.replacement);
}

void ChamsPaint(void* renderer, void* material) {
    auto it = painted.find(renderer);
    if (it == painted.end()) {
        void* original = Call(ca.getShared, renderer);
        size_t n = original ? ((Il2Array*)original)->length : 0;
        if (!n || n > 32) return;
        Painted p = {};
        p.self = ca.pin(renderer, false);
        p.original = ca.pin(original, false);
        void* copy = ca.newArray(ca.materialClass, n);
        p.replacement = ca.pin(copy, false);
        it = painted.emplace(renderer, p).first;
    }
    Painted& p = it->second;
    Il2Array* copy = (Il2Array*)chamsTarget(p.replacement);
    for (size_t i = 0; i < copy->length; i++) copy->items[i] = material;   // the material itself is held by the chamsMat handle
    p.material = material;
    p.wanted = true;
    SetShared(renderer, copy);
}

void ChamsCollect(void* player, void* type, int group) {
    void* material = ChamsGetMaterial(group);
    if (!material) return;
    Il2Array* all = (Il2Array*)Children(player, type);
    if (!all) return;
    for (size_t i = 0; i < all->length && i < 64; i++)
        if (Alive(all->items[i])) ChamsPaint(all->items[i], material);
}

void ChamsColor(int group, const float* rgb) {
    void* material = chamsMat[group].object;
    if (!Alive(material)) return;
    float color[4] = { rgb[0], rgb[1], rgb[2], cfg.chamsStyle == 2 ? cfg.chamsAlpha : 1.0f };
    SetColor(material, color);
}

void ChamsTick() {
    static uint32_t next = 0;
    if (!ca.ready) return;
    uint32_t now = NowMs();
    if (now >= next) {
        next = now + kChamsScanMs;
        for (auto& it : painted) it.second.wanted = false;
        if (cfg.chamsEnemy)
            for (auto& it : alive) {
                void* player = it.first;
                if (player == localPlayer || !localPlayer || !Ptr(player, oBot)) continue;   // bots only
                if (cfg.teamCheck && Team(player) == localTeam) continue;
                ChamsCollect(player, ca.skinnedType, kChamsEnemy);
                ChamsCollect(player, ca.meshType, kChamsEnemy);
            }
        if (localPlayer && cfg.chamsHands) ChamsCollect(localPlayer, ca.skinnedType, kChamsHands);
        if (localPlayer && cfg.chamsWeapon) ChamsCollect(localPlayer, ca.meshType, kChamsWeapon);
        for (auto it = painted.begin(); it != painted.end();)
            if (!it->second.wanted) { ChamsDrop(it->second, it->first); it = painted.erase(it); }
            else ++it;
    }
    ChamsColor(kChamsEnemy, cfg.chamsColor);
    ChamsColor(kChamsHands, cfg.handsColor);
    ChamsColor(kChamsWeapon, cfg.weaponColor);
}
