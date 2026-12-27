// World visuals: camera FOV and sky through Camera, fog and ambient light through engine icalls.
// Included inside the anonymous namespace of esp.cpp. Originals are restored when a toggle goes off.
struct Rgba { float r, g, b, a; };

struct WorldApi {
    void *setFov, *getFov, *setFlags, *getFlags, *setBack, *getBack;
    bool (*getFog)(); void (*setFog)(bool);
    int (*getFogMode)(); void (*setFogMode)(int);
    float (*getFogStart)(); void (*setFogStart)(float);
    float (*getFogEnd)(); void (*setFogEnd)(float);
    void (*getFogColor)(Rgba*); void (*setFogColor)(const Rgba*);
    void (*getAmbient)(Rgba*); void (*setAmbient)(const Rgba*);
    bool Fov() const { return setFov && getFov; }
    bool Sky() const { return setFlags && getFlags && setBack && getBack; }
    bool Fog() const { return getFog && setFog && getFogMode && setFogMode && getFogStart && setFogStart &&
                              getFogEnd && setFogEnd && getFogColor && setFogColor; }
    bool Ambient() const { return getAmbient && setAmbient; }
} wa;

void WorldTick() {
    void* camera = Call(mMainCamera, nullptr);
    if (!camera) return;
    static void* last = nullptr;
    static float baseFov = 0, ourFov = 0;
    static bool skyOn = false, fogOn = false, ambientOn = false, fog0;
    static int flags0, mode0;
    static float start0, end0;
    static Rgba back0, fogColor0, ambient0;
    if (camera != last) { last = camera; skyOn = false; baseFov = ourFov = 0; }   // new camera, fresh values

    float now = 0;
    if (wa.Fov() && Value(wa.getFov, camera, now)) {
        if (fabsf(now - ourFov) > 0.01f) baseFov = now;          // the game changed it
        bool scoped = baseFov < 50.0f;                           // leave sniper scopes alone
        float want = cfg.worldFov && !scoped ? cfg.fovValue : baseFov;
        if (baseFov > 0 && fabsf(want - now) > 0.01f) Call(wa.setFov, camera, &want);
        ourFov = want;
    }
    if (wa.Sky()) {
        if (cfg.sky) {
            if (!skyOn) skyOn = Value(wa.getFlags, camera, flags0) && Value(wa.getBack, camera, back0);
            if (skyOn) {
                int solid = 2;                                   // CameraClearFlags.SolidColor
                Rgba c = { cfg.skyColor[0], cfg.skyColor[1], cfg.skyColor[2], 1 };
                Call(wa.setFlags, camera, &solid);
                Call(wa.setBack, camera, &c);
            }
        } else if (skyOn) { Call(wa.setFlags, camera, &flags0); Call(wa.setBack, camera, &back0); skyOn = false; }
    }
    if (wa.Fog()) {
        if (cfg.fog) {
            if (!fogOn) {
                fog0 = wa.getFog(); mode0 = wa.getFogMode(); start0 = wa.getFogStart(); end0 = wa.getFogEnd();
                wa.getFogColor(&fogColor0);
                fogOn = true;
            }
            Rgba c = { cfg.fogColor[0], cfg.fogColor[1], cfg.fogColor[2], 1 };
            wa.setFog(true); wa.setFogMode(1);                   // linear
            wa.setFogStart(cfg.fogStart); wa.setFogEnd(fmaxf(cfg.fogEnd, cfg.fogStart + 1));
            wa.setFogColor(&c);
        } else if (fogOn) {
            wa.setFog(fog0); wa.setFogMode(mode0); wa.setFogStart(start0); wa.setFogEnd(end0); wa.setFogColor(&fogColor0);
            fogOn = false;
        }
    }
    if (wa.Ambient()) {
        if (cfg.ambient) {
            if (!ambientOn) { wa.getAmbient(&ambient0); ambientOn = true; }
            Rgba c = { cfg.ambientColor[0], cfg.ambientColor[1], cfg.ambientColor[2], 1 };
            wa.setAmbient(&c);
        } else if (ambientOn) { wa.setAmbient(&ambient0); ambientOn = false; }
    }
}
