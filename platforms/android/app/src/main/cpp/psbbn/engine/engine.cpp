#include "engine.h"
#include "log.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <fstream>

namespace bn {

std::string keyName(uint32_t k) {
    std::string s;
    for (int i = 0; i < 4; i++) { char c = (char)(k >> (8 * i)); s += (c >= 32 && c < 127) ? c : '?'; }
    return s;
}

const char* objTypeName(ObjType t) {
    static const char* n[] = {"Null", "Scene", "Camera", "Plane", "Plane3x3", "Label", "LabelShadow", "Textbox", "Edit",
                              "Prim", "Model", "Crystal", "Cloud", "Defocus", "Hermite"};
    return n[(int)t];
}

// ---------------- Object ----------------
// Transform inherited by children: position, rotation, scale. localScale (SetLocalScale) sizes only the
// object's own geometry (a Plane is a unit quad scaled by it), so it is applied in drawMatrix().
mat4 Object::localMatrix() const {
    return mat4::translate(pos.x, pos.y, pos.z) * mat4::fromQuat(quat) * mat4::scale(mirrorX ? -scale.x : scale.x, scale.y, scale.z);
}
mat4 Object::worldMatrix() const {
    mat4 m = localMatrix();
    for (const Object* p = parent; p && p->type != ObjType::Scene; p = p->parent) m = p->localMatrix() * m;
    return m;
}
vec4 Object::worldColor() const {
    // bn Object::GetWorldColor / Scene::draw_objs: an object's own colour times its Scene's colour.
    // A parent's colour does NOT propagate to its children.
    vec4 c = color;
    if (scene && scene != this) { c.x *= scene->color.x; c.y *= scene->color.y; c.z *= scene->color.z; c.w *= scene->color.w; }
    return c;
}
bool Object::effectiveVisible() const {
    if (!visible) return false;
    for (const Object* p = parent; p; p = p->parent) if (!p->visible || !p->childrenVisible) return false;
    return true;
}

// ---------------- Animation ----------------
// bn Animation::DoFunc: the easing numbers scripts pass to Anim* and AnimTimerManager.
static float ease(int func, float t) {
    if (t >= 1) return 1;
    if (t <= 0) return 0;
    switch (func) {
    case 2: return sqrtf(t);                                 // slower (decelerate)
    case 3: return t * t;                                    // faster (accelerate)
    case 4: return t * t * (3 - 2 * t);                      // interpolate (hermite with zero tangents)
    case 5: return 0.5f - 0.5f * cosf(t * (float)M_PI);      // anguler (sine)
    default: return t;                                       // 1 linear
    }
}

// bn Animation::Animation(ms, delayMs, func): the duration is rounded to whole frames; the exponent
// curve's per-frame share depends on that frame count.
void Animation::init(float durMs, float delayMs, int func) {
    mode = func; delay = delayMs * 0.001f; t = 0; acc = 0; value = 0; state = 0;
    int n = (int)lroundf(durMs * 0.001f / kFrame);
    duration = std::max(kFrame, n * kFrame * 0.999999f);
    if (func == 6) {
        static const float shortK[5] = {1.0f, 0.9615f, 0.78125f, 0.6369f, 0.5291f};
        k = n < 5 ? shortK[std::max(0, n)] : 1.0f / ((n - 5) * 0.333333f + 2.2f);
    }
}

// bn DoFuncExponent: each frame closes a share k of the remaining distance, gentler during the first
// part of the duration; it ends when the value reaches 1 in float precision.
static float exponentStep(const Animation& a, float u) {
    float lead = 1.0f / (a.duration * 3 + 1);
    float s = a.k;
    if (u < lead) { float f = std::min(1.0f, a.duration * 0.5f); s *= f + u * ((1 - f) / lead); }
    return a.value + (1 - a.value) * s;
}

float Animation::finishEps = 0;

float Animation::step(float dt) {
    if (state) return value;
    t += dt;
    float local = t - delay;
    if (local < 0) return value;
    if (mode == 6) {
        // stepped per 60 Hz frame whatever the display rate, as on the PS2
        acc += std::min(dt, local);
        while (acc >= kFrame && !state) {
            acc -= kFrame;
            float u = std::max(0.0f, local - acc) / duration;
            value = exponentStep(*this, u);
            if (value >= 1 - finishEps) { value = 1; state = 1; }
        }
        return value;
    }
    float u = duration > 0 ? std::min(1.0f, local / duration) : 1.0f;
    value = ease(mode, u);
    if (u >= 1) { value = 1; state = 1; }
    return value;
}

bool Animation::apply(Object* o, float dt) {
    if (state) return false;
    if (t + dt < delay) { t += dt; return true; }
    float e = step(dt);
    auto lerp = [&](const vec4& a, const vec4& b) { return a + (b - a) * e; };
    switch (kind) {
    case K("ANMP"):
        if (hermite) {
            float u2 = e * e, u3 = u2 * e;
            float h1 = 2 * u3 - 3 * u2 + 1, h2 = -2 * u3 + 3 * u2, h3 = u3 - 2 * u2 + e, h4 = u3 - u2;
            o->pos = from * h1 + to * h2 + p0 * h3 + p1 * h4; o->pos.w = 1;
        } else { o->pos = lerp(from, to); o->pos.w = 1; }
        break;
    case K("ANMR"):
        o->mirrorX = false;
        if (euler) { vec4 r = lerp(from, to); o->quat = quatFromEuler(r.x, r.y, r.z); }
        else o->quat = quatSlerp(from, to, e);
        break;
    case K("ANMS"): o->scale = lerp(from, to); break;
    case K("ANMC"): o->color = lerp(from, to); break;
    default: break; // ANMT: timer only
    }
    return !state;
}

// ---------------- Script ----------------
Script::Script(SceneWindow* w, Object* o, const std::string& id_, const std::string& entry_, const std::string& args_)
    : win(w), owner(o), id(id_), entry(entry_), args(args_) {
    auto it = w->scripts.find(id);
    std::string src = it != w->scripts.end() ? it->second.src : id;
    std::vector<uint8_t> data;
    if (!w->engine->vfs.read(src, data, w->dir)) { LOGE("script %s: cannot read %s", id.c_str(), src.c_str()); return; }
    std::string err;
    if (!amx.load(data, &err)) { LOGE("script %s: %s", id.c_str(), err.c_str()); return; }
    amx.name = w->name + ":" + id + (entry.empty() ? "" : "/" + entry);
    amx.userData[K("HOBJ")] = o ? o->handle : 0;
    w->engine->registerNatives(*this);
    ok_ = true;
}

std::string Script::arg(const std::string& key) const {
    // args look like "key=value;key2=value2" (game.amx: "msg=%s;yes=%s;no=%s")
    size_t i = 0;
    while (i < args.size()) {
        size_t e = args.find(';', i); if (e == std::string::npos) e = args.size();
        std::string kv = args.substr(i, e - i);
        size_t eq = kv.find('=');
        std::string k = kv.substr(0, eq);
        while (!k.empty() && k[0] == ' ') k.erase(0, 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        if (k == key) return eq == std::string::npos ? "" : kv.substr(eq + 1);
        i = e + 1;
    }
    return "";
}

void Script::run() {
    if (state >= 2) return;
    if (waitFrames > 0) { waitFrames--; return; }
    cell ret = 0;
    int err;
    if (state == 0) {
        state = 1;
        int idx = AMX_EXEC_MAIN;
        if (!entry.empty()) {
            idx = amx.findPublic(entry);
            if (idx < 0) { LOGE("%s: no public '%s'", amx.name.c_str(), entry.c_str()); state = 2; return; }
        }
        err = amx.exec(&ret, idx);
    } else {
        err = amx.exec(&ret, AMX_EXEC_CONT);
    }
    if (err == AMX_ERR_SLEEP) return;
    if (state != 3) state = 2;
    if (err > 1) LOGE("%s: finished with error %d", amx.name.c_str(), err);
    else LOGI("%s: finished (ret %d)", amx.name.c_str(), ret);
}

// ---------------- SceneWindow ----------------
SceneWindow::SceneWindow(Engine* e, const std::string& u, const std::string& a, int m) : engine(e), uri(u), args(a), mode(m) {}
SceneWindow::~SceneWindow() = default;

std::string SceneWindow::fullPath(const std::string& rel) const {
    if (rel.rfind("file:", 0) == 0 || rel.rfind("http", 0) == 0) return rel;
    return engine->vfs.toUri(engine->vfs.resolve(rel, dir));
}

int SceneWindow::nodeHandle(XmlNode* n) {
    if (!n) return 0;
    for (size_t i = 0; i < nodeTable.size(); i++) if (nodeTable[i] == n) return (int)i + 1;
    nodeTable.push_back(n);
    return (int)nodeTable.size();
}

bool SceneWindow::load() {
    std::string path = engine->vfs.resolve(uri);
    dir = dirOf(path);
    name = path.substr(dir.size() + 1);
    std::vector<uint8_t> d;
    if (!engine->vfs.read(uri, d)) { LOGE("window: cannot read %s", path.c_str()); return false; }
    std::string err;
    doc = parseXml(std::string(d.begin(), d.end()), &err);
    if (!doc) { LOGE("window: bad xml %s: %s", path.c_str(), err.c_str()); return false; }
    resource = doc->firstElement();
    if (!resource) return false;
    if (engine->platform.patchXml) engine->platform.patchXml(name, *resource);
    screenW = atoi(resource->get("screen_w", "640").c_str());
    screenH = atoi(resource->get("screen_h", "480").c_str());
    for (auto& c : resource->children) {
        if (c->tag.empty()) continue;
        ResourceDef r{c->get("id"), c->get("src"), c->get("type"), c->get("group"), c.get()};
        if (c->tag == "SCRIPT") scripts[r.id] = r;
        else if (c->tag == "IMG") images[r.id] = r;
        else if (c->tag == "LINK") { r.src = c->get("href"); links[r.id] = r; }
    }
    // Scene graph roots: a perspective 3D scene with its camera, and a 2D overlay (Disp2D).
    scene = engine->create(ObjType::Scene, nullptr, this);
    camera = engine->create(ObjType::Camera, scene, this);
    scene2d = engine->create(ObjType::Scene, nullptr, this);
    scene2d->is2D = true;
    camera2d = engine->create(ObjType::Camera, scene2d, this);
    camera2d->is2D = true;
    // Disp2D: same perspective model, camera placed so the z=0 plane maps 1:1 to screen pixels
    camera2d->pos = vec4(screenW / 2.0f, screenH / 2.0f, -camera2d->vsD, 1);
    LOGI("window %s: %zu scripts, %zu images, %zu links", name.c_str(), scripts.size(), images.size(), links.size());
    return true;
}

void SceneWindow::start() {
    if (!scripts.count("main")) return;
    auto s = std::make_unique<Script>(this, scene, "main", "", args);
    if (s->ok()) {
        scene->hook[K("SMAL")] = (intptr_t)s.get();
        scriptList.push_back(std::move(s));
    }
}

// ---------------- Engine ----------------
bool Engine::init(const std::string& root, std::string* err) {
    vfs.root = root;
    if (!vfs.exists("file:/opt0/bn/script/top.xml")) { if (err) *err = "assets missing: " + vfs.resolve("file:/opt0/bn/script/top.xml"); return false; }
    systemParams[603] = 0;
    return true;
}

bool Engine::openWindow(const std::string& uri, int mode, const std::string& args) {
    auto w = std::make_unique<SceneWindow>(this, uri, args, mode);
    if (!w->load()) return false;
    SceneWindow* raw = w.get();
    // keep draw order: bg(1) < main(0 placed after bg) < fg(2) < modal(3)
    auto rank = [](int m) { return m == 1 ? 0 : m == 0 ? 1 : m; };
    auto pos = std::find_if(windows.begin(), windows.end(), [&](auto& x) { return rank(x->mode) > rank(mode); });
    if (mode == 0) { // replacing the main window
        for (auto& x : windows) if (x->mode == 0) x->closing = true;
    }
    windows.insert(pos, std::move(w));
    raw->start();
    return true;
}

Object* Engine::create(ObjType t, Object* parent, SceneWindow* w) {
    auto o = std::make_unique<Object>();
    o->handle = nextHandle++;
    o->type = t;
    o->win = w;
    o->parent = parent;
    o->scene = t == ObjType::Scene ? o.get() : (parent ? parent->scene : nullptr);
    if (parent) parent->children.push_back(o.get());
    Object* raw = o.get();
    objects[raw->handle] = std::move(o);
    return raw;
}

void Engine::destroy(Object* o) {
    if (!o || o->destroyed) return;
    for (Object* c : std::vector<Object*>(o->children)) destroy(c);
    if (o->parent) {
        auto& v = o->parent->children;
        v.erase(std::remove(v.begin(), v.end(), o), v.end());
    }
    if (auto it = o->hook.find(K("SMAL")); it != o->hook.end() && it->second) ((Script*)it->second)->state = 3;
    o->destroyed = true;
    o->children.clear();
}

int Engine::addTexture(Image&& img, const std::string& source) {
    auto t = std::make_unique<Texture>();
    t->id = nextTex++;
    t->img = std::move(img);
    t->source = source;
    int id = t->id;
    textures[id] = std::move(t);
    return id;
}

int Engine::loadTexture(const std::string& uri, const std::string& baseDir, int* w, int* h) {
    if (uri.find("pfs:/") != std::string::npos) {
        // per-game HDD-app resources ("pfs:/PP.ROMnnnn/res/..."): only the cover exists, as a file next to the ROM
        const GameEntry* g = gameByUri(uri.substr(uri.find("pfs:/")));
        if (!g || g->cover.empty() || uri.find("jkt_001") == std::string::npos) return 0;
        if (auto it = texCache.find(g->cover); it != texCache.end() && textures.count(it->second)) {
            if (w) *w = texture(it->second)->img.w;
            if (h) *h = texture(it->second)->img.h;
            return it->second;
        }
        std::ifstream f(g->cover, std::ios::binary);
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
        Image img;
        if (d.empty() || !decodeImage(d, img)) { LOGW("cover undecodable: %s", g->cover.c_str()); return 0; }
        // PSBBN's jackets are square: box art (3:4 and the like) is cut to its centre square.
        if (img.w != img.h && img.w > 0 && img.h > 0) {
            int s = std::min(img.w, img.h), x0 = (img.w - s) / 2, y0 = (img.h - s) / 2;
            Image sq;
            sq.w = sq.h = s;
            sq.rgba.resize(size_t(s) * s * 4);
            for (int y = 0; y < s; y++)
                std::memcpy(&sq.rgba[size_t(y) * s * 4], &img.rgba[(size_t(y0 + y) * img.w + x0) * 4], size_t(s) * 4);
            img = std::move(sq);
        }
        if (w) *w = img.w;
        if (h) *h = img.h;
        int id = addTexture(std::move(img), g->cover);
        texCache[g->cover] = id;
        return id;
    }
    std::string path = vfs.resolve(uri, baseDir);
    auto it = texCache.find(path);
    if (it != texCache.end() && textures.count(it->second)) {
        Texture* t = texture(it->second);
        if (w) *w = t->img.w;
        if (h) *h = t->img.h;
        return it->second;
    }
    std::vector<uint8_t> d;
    if (!vfs.read(path, d)) { LOGW("texture missing: %s", path.c_str()); return 0; }
    Image img;
    if (!decodeImage(d, img)) { LOGW("texture undecodable: %s", path.c_str()); return 0; }
    if (w) *w = img.w;
    if (h) *h = img.h;
    int id = addTexture(std::move(img), path);
    texCache[path] = id;
    return id;
}

// Label text -> texture (re-rendered when the text or size changes). w/h are the quad size in scene units.
// bn's UI fonts are /opt0/bn/fonts/SGR_SE1.PST (Latin) and SGR_SCE.PST (Japanese): TrueType behind PSBBN's
// libfreetype stream layer, which skips a 0x51F-byte header and XORs each byte at file offset p with key[p % 3973],
// key[] being the low bytes of the LCG s = (0xC5 * s + 0x18A) mod 65536 seeded with 0x15.
static bool decryptPst(const std::vector<uint8_t>& d, std::vector<uint8_t>& out) {
    const size_t hdr = 0x51f;
    if (d.size() <= hdr + 12) return false;
    uint8_t key[3973];
    uint32_t st = 0x15;
    for (int i = 0; i < 3973; i++) { st = (0xc5 * st + 0x18a) % 65536; key[i] = (uint8_t)st; }
    out.resize(d.size() - hdr);
    for (size_t p = hdr; p < d.size(); p++) out[p - hdr] = d[p] ^ key[p % 3973];
    return out[0] == 0 && out[1] == 1 && out[2] == 0 && out[3] == 0; // sfnt version 1.0
}

void Engine::ensureFonts() {
    if (fontsTried) return;
    fontsTried = true;
    std::vector<std::vector<uint8_t>> fonts;
    for (const char* p : {"/opt0/bn/fonts/SGR_SE1.PST", "/opt0/bn/fonts/SGR_SCE.PST"}) {
        std::vector<uint8_t> d, ttf;
        if (vfs.read(p, d) && decryptPst(d, ttf)) fonts.push_back(std::move(ttf));
        else LOGW("font %s missing or undecodable; falling back to system fonts", p);
    }
    setBnFonts(std::move(fonts));
}

int Engine::labelTexture(Object* o, float& w, float& h) {
    float fs = (float)o->optI(K("FSIZ"), 0, 24);
    if (fs <= 0) fs = 24;
    const float oversample = 2.0f; // crisp on 1080p panels
    float pitch = o->optI(K("AP64"), 0, 64) / 64.0f; // PLTM ascii char pitch (Label default 64 = +1 px)
    std::string key = o->text + "\x01" + std::to_string(fs) + "\x01" + std::to_string(pitch);
    if (o->text.empty()) return 0;
    if (key != o->textKey || !texture(o->textTex)) {
        Image img;
        ensureFonts();
        if (!renderTextImage(fontPaths, o->text, fs * oversample, img, (int)oversample, pitch)) return 0;
        if (Texture* t = texture(o->textTex)) { t->img = std::move(img); t->dirty = true; }
        else o->textTex = addTexture(std::move(img), "label");
        o->textKey = key;
    }
    Texture* t = texture(o->textTex);
    w = t->img.w / oversample; h = t->img.h / oversample;
    return o->textTex;
}

int Engine::cloudTexture() {
    const std::string key = "cloud_pattern";
    if (auto it = texCache.find(key); it != texCache.end()) return it->second;
    std::vector<uint8_t> d;
    int id = 0;
    if (vfs.read("/opt0/bn/data/tex/cloud_pattern_0000.raw", d) && d.size() == 256 * 256 * 4) {
        Image img; img.w = img.h = 256; img.rgba.resize(d.size());
        for (size_t i = 0; i < d.size(); i += 4) {   // grey puff, alpha in PS2 0..0x80 range
            img.rgba[i] = d[i]; img.rgba[i + 1] = d[i + 1]; img.rgba[i + 2] = d[i + 2];
            img.rgba[i + 3] = (uint8_t)std::min(255, d[i + 3] * 2); // PS2 alpha 0x80 = 1.0
        }
        id = addTexture(std::move(img), key);
    } else {
        // procedural fallback: radial falloff
        Image img; img.w = img.h = 64; img.rgba.resize(64 * 64 * 4);
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
            float dx = (x - 31.5f) / 32, dy = (y - 31.5f) / 32, r = std::min(1.0f, sqrtf(dx * dx + dy * dy));
            uint8_t* px = &img.rgba[(y * 64 + x) * 4];
            px[0] = px[1] = px[2] = 255; px[3] = (uint8_t)(255 * (1 - r) * (1 - r));
        }
        id = addTexture(std::move(img), key);
    }
    texCache[key] = id;
    return id;
}


const std::vector<uint8_t>& Engine::cloudLut() {
    // Cloud::CalcAlphaValue mode 3 indexes a 4096-byte noise table in bn's .data (vaddr 0x100b4b38).
    // It is read from the user's own bn binary; nothing is bundled.
    if (cloudLutTried) return cloudLutData;
    cloudLutTried = true;
    std::vector<uint8_t> f;
    if (!vfs.read("/opt0/bn/bn", f) || f.size() < 52 || memcmp(f.data(), "\x7f" "ELF", 4) != 0) return cloudLutData;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, &f[o], 4); return v; };
    auto u16 = [&](size_t o) { uint16_t v; memcpy(&v, &f[o], 2); return v; };
    uint32_t shoff = u32(32); uint16_t shentsize = u16(46), shnum = u16(48);
    const uint32_t want = 0x100b4b38;
    for (int k = 0; k < shnum; k++) {
        size_t h = shoff + (size_t)k * shentsize;
        if (h + 40 > f.size()) break;
        uint32_t type = u32(h + 4), addr = u32(h + 12), off = u32(h + 16), size = u32(h + 20);
        if (type == 1 && addr <= want && want + 4096 <= addr + size && off + (want - addr) + 4096 <= f.size()) {
            std::vector<uint8_t> t(f.begin() + off + (want - addr), f.begin() + off + (want - addr) + 4096);
            long sum = 0; for (uint8_t b : t) sum += b;
            if (t[0] == 127 && sum / 4096 > 110 && sum / 4096 < 145) cloudLutData = std::move(t); // sanity: smooth table, mean ~127
            break;
        }
    }
    if (cloudLutData.empty()) LOGW("cloud LUT not found in /opt0/bn/bn; using a smooth fallback");
    return cloudLutData;
}

// Cloud::CalcAlphaValue(mode, puffPos) -> 0..255 (may exceed 255; DrawThis clamps)
static int cloudAlpha(Engine& e, int mode, const vec4& p) {
    float x = p.x, y = p.y, z = p.z;
    switch (mode) {
    case 0: { float r = std::min(x * x + y * y + z * z, 0.25f); return (int)((1 - 4 * r) * 255); }
    case 1: {
        float r = std::min(x * x + y * y + z * z, 0.25f), q = std::min(x * x + y * y, 0.09f);
        float a = 1 - 4 * r, b = std::max(0.0f, 1 - q * 11.111111f);
        return (int)((a - b) * 2 * 255);
    }
    case 3: {
        const auto& lut = e.cloudLut();
        int t = (int)((long long)e.cloudFrame * 0x1000 / 0x34bc0);
        int idx = (int)((x + 1.5f) * 4096 / 3) + t;
        idx = ((idx % 4096) + 4096) % 4096;
        float v = lut.empty() ? 127.5f + 127.5f * sinf(idx * 6.2831853f / 4096 * 3) : (float)lut[idx];
        return (int)(v * ((0.25f - y * y) * 4) * ((0.25f - z * z) * 4));
    }
    default: { float r = std::min(x * x + y * y + z * z, 0.25f); return (int)((1 - 4 * r) * 255); }
    }
}

// Cloud(parent, 100, 50) constructor: per puff six rand() draws, u = (rand() % 65536) / 65536: position
// (u*3-1.5, u-0.5, u-0.5) and velocity (u*0.0002-0.0001) x3, the z velocity then zeroed; coloured set first.
void Engine::cloudInitPuffs(Object* o) {
    const int nColour = 100, nWhite = 50;
    o->puffs.assign(nColour + nWhite, Object::Puff{});
    auto u = [&] { return (bnRand() % 65536) / 65536.0f; };
    for (int k = 0; k < nColour + nWhite; k++) {
        auto& p = o->puffs[k];
        p.white = k >= nColour;
        float x = u() * 3 - 1.5f, y = u() - 0.5f, z = u() - 0.5f;
        float vx = u() * 0.0002f - 0.0001f, vy = u() * 0.0002f - 0.0001f;
        (void)u();
        p.pos = vec4(x, y, z, 1);
        p.vel = vec4(vx, vy, 0, 0);
    }
    o->cloudColorKey = vec4(-1, -1, -1, -1);
}

void Engine::collectCloud(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha) {
    // Port of Cloud::DrawThis. Set 1: the first NSPR of 100 coloured puffs, BlendFunc 2 (additive).
    // Set 2: the first NDSP of 50 white puffs, BlendFunc 1 (alpha), alpha/4.
    const int nColour = 100, nWhite = 50;
    if ((int)o->puffs.size() != nColour + nWhite) cloudInitPuffs(o);
    if (o->cloudColorKey.x != o->color.x || o->cloudColorKey.y != o->color.y || o->cloudColorKey.z != o->color.z || o->cloudColorKey.w != o->color.w) {
        // Cloud::InitColor (on a colour change): each coloured puff gets colour + (u*2*CDW - CDW) per channel,
        // u = (rand() % 65536) / 65536, drawn r,g,b,a in turn; white puffs keep 1,1,1,1
        float dev[4] = {0, 0, 0, 0};
        for (int k = 0; k < 4; k++) dev[k] = o->optF(K("CDW "), k, 0.0f);
        float b[4] = {o->color.x, o->color.y, o->color.z, o->color.w};
        for (auto& p : o->puffs) {
            if (p.white) { for (int k = 0; k < 4; k++) p.rgba[k] = 1; continue; }
            for (int k = 0; k < 4; k++) {
                float u = (bnRand() % 65536) / 65536.0f;
                float v = b[k] + (u * (dev[k] + dev[k]) - dev[k]);
                p.rgba[k] = v < 0 ? 0 : v >= 1 ? 1 : roundf(v * 255) / 255;
            }
        }
        o->cloudColorKey = o->color;
    }
    int nspr = o->optI(K("NSPR"), 0, nColour) % nColour, ndsp = o->optI(K("NDSP"), 0, nWhite);
    if (ndsp > nWhite) ndsp = nWhite;
    int mode = o->optI(K("RAYM"), 0, 3);
    cloudFrame++;
    if (cloudFrame >= 0x34bc1) cloudFrame -= 0x34bc0;
    int tex = cloudTexture();
    vec4 sc = (o->scene && o->scene != o) ? o->scene->color : vec4(1, 1, 1, 1); // gm Color = scene colour
    mat4 model = o->worldMatrix() * mat4::scale(o->localScale.x, o->localScale.y, o->localScale.z);
    Object* cam = o->win ? o->win->camera : nullptr;
    mat4 camRot = cam ? cam->worldMatrix() : mat4::identity();
    camRot.m[12] = camRot.m[13] = camRot.m[14] = 0;
    for (int set = 0; set < 2; set++) {
        int first = set == 0 ? 0 : nColour, count = set == 0 ? nspr : ndsp;
        for (int k = first; k < first + count; k++) {
            auto& p = o->puffs[k];
            int a = cloudAlpha(*this, mode, p.pos);
            if (a > 255) a = 255;
            if (a <= 0) continue;
            if (set == 1) a >>= 2;
            DrawItem d;
            vec4 wp = model.apply(vec4(p.pos.x, p.pos.y, p.pos.z, 1));
            // sprite (-0.3,-0.25)..(0.3,0.25) scaled by the local scale, facing the camera
            d.mvp = vp * mat4::translate(wp.x, wp.y, wp.z) * camRot * mat4::scale(o->localScale.x * 0.6f, o->localScale.y * 0.5f, 1);
            d.tex = tex;
            // Cloud sends raw vertex colour bytes; GS modulate treats 0x80 as 1.0, so 0xff is ~2x.
            const float vk = 255.0f / 128.0f;
            d.color[0] = p.rgba[0] * vk * sc.x; d.color[1] = p.rgba[1] * vk * sc.y; d.color[2] = p.rgba[2] * vk * sc.z;
            d.color[3] = a / 255.0f * sc.w * alpha;
            float v[4][3] = {{-0.5f, 0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}};
            float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
            memcpy(d.verts, v, sizeof v); memcpy(d.uvs, uv, sizeof uv);
            d.blend = set == 0 ? 1 : 0;
            d.depth = d.mvp.apply(vec4(0, 0, 0, 1)).w;
            if (d.color[3] > 0.002f) out.push_back(d);
        }
    }
}

int Engine::builtinTexture(int n) {
    // bn GetResource(n): table of system textures in bn's .data (index order from the binary)
    static const char* table[] = {
        "https", "dot", "grid", nullptr, nullptr, "spin", "btn_d", "btn_r", "btn_u", "btn_l",
        "focus", "bar1", "bar2", "bar3", "radio", nullptr, "editbox", "busy", "biff", "scrbar1",
        "scrbar2", "scrbar3", "window1", "check0", "check1", "btn_l1", "btn_r1", "psbblogo", "button0", "button1"};
    std::string key = "builtin:" + std::to_string(n);
    auto it = texCache.find(key);
    if (it != texCache.end()) return it->second;
    int id = 0;
    if (n >= 0 && n < (int)(sizeof table / sizeof *table) && table[n])
        id = loadTexture(std::string("/opt0/bn/data/tex/") + table[n] + ".tm2", "");
    if (!id) {
        LOGW("GetResource(%d): no texture, using white", n);
        Image img; img.w = img.h = 8; img.rgba.assign(8 * 8 * 4, 255);
        id = addTexture(std::move(img), key);
    }
    texCache[key] = id;
    return id;
}

void Engine::tickObject(Object* o, double dt) {
    o->prePos = o->pos;   // bn GetPrePos: where the object was before this frame's motion
    const float rate = o->win && o->win->mode == 0 ? timerBoost : 1.0f;
    // Sped up, an exponent's last fraction of a pixel is not waited out.
    Animation::finishEps = rate > 1.01f ? 0.04f : 0.0f;
    for (auto& a : o->anims) {
        // A cover takes its image only once its fade is over, and every step of a fast scroll starts the
        // fades again: then they finish at once, or the covers would go by blank.
        float k = a->kind == K("ANMC") && rate > 1.5f ? 1000.0f : rate;
        a->apply(o, (float)dt * k);
    }
    for (auto& p : o->puffs) { // Cloud::UpdatePosition (per 60 Hz frame), wrapped in the box; white puffs move 2x
        float m = p.white ? 2.0f : 1.0f;
        p.pos.x += p.vel.x * m; p.pos.y += p.vel.y * m;
        if (p.pos.x > 1.5f) p.pos.x -= 3; else if (p.pos.x < -1.5f) p.pos.x += 3;
        if (p.pos.y > 0.5f) p.pos.y -= 1; else if (p.pos.y < -0.5f) p.pos.y += 1;
    }
    if (o->suicideFrames > 0 && --o->suicideFrames == 0) { destroy(o); return; }
    for (Object* c : std::vector<Object*>(o->children)) if (!c->destroyed) tickObject(c, dt);
}

void Engine::tick(double dt) {
    frame++;
    time += dt;
    {
        uint32_t held = pad.buttons;
        if (swapEnter) { // padSwapEnter(): exchange Circle/Cross so the scripts' "enter" is the bottom button
            uint32_t sw = held & ~(PAD_CIRCLE | PAD_CROSS);
            if (held & PAD_CIRCLE) sw |= PAD_CROSS;
            if (held & PAD_CROSS) sw |= PAD_CIRCLE;
            held = sw;
        }
        padHeld = held;
        padPressed = held & ~prevHeld;
        padReleased = prevHeld & ~held;
        if (padPressed) { padRepeat = padPressed; padHoldFrames = 0; }
        else if (held) { padHoldFrames++; padRepeat = (padHoldFrames >= 24 && (padHoldFrames - 24) % 5 == 0) ? held : 0; }
        else padRepeat = 0;
        prevHeld = held;
    }
    // windows marked closing are removed once their scripts are done
    for (auto& w : windows) if (w->closing) { // tear down the old window's objects
        if (w->scene) destroy(w->scene);
        if (w->scene2d) destroy(w->scene2d);
    }
    windows.erase(std::remove_if(windows.begin(), windows.end(), [](auto& w) { return w->closing; }), windows.end());
    for (size_t i = 0; i < windows.size(); i++) {
        SceneWindow* w = windows[i].get();
        // scripts may attach more scripts while running: iterate by index
        for (size_t k = 0; k < w->scriptList.size(); k++) w->scriptList[k]->run();
        w->scriptList.erase(std::remove_if(w->scriptList.begin(), w->scriptList.end(), [](auto& s) { return s->state >= 2 && s->queue.empty() && s->state == 3; }), w->scriptList.end());
        tickObject(w->scene, dt);
        tickObject(w->scene2d, dt);
    }
    prevPad = pad;
    // navigation requested by scripts (xmlLoadStart target 0 = main window, 1 = bg window)
    auto nav = std::move(pendingNav);
    pendingNav.clear();
    for (auto& r : nav) {
        LOGI("navigate %s -> %s (%s)", r.mode == 1 ? "bg" : "main", r.uri.c_str(), r.args.c_str());
        if (r.mode == 1) for (auto& w : windows) if (w->mode == 1) w->closing = true;
        if (!openWindow(r.uri, r.mode, r.args)) LOGE("navigate: cannot open %s", r.uri.c_str());
    }
}

// bn Plane::DrawThis: a Plane is a list of items (NUM), each drawn with its own colour (COLR, else the plane's DIFF),
// blend (ALPH), geometry rect (CLIP), texture crop (CROP, else the plane's), flips (DISP bits 0x10/0x20) and offset (POS).
// The shape comes from the plane: margined 3x3 (MGN/MGNT), edge-faded (FDEG), gouraud corners (COL4) or a flat quad.
void Engine::collectPlane(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha) {
    Texture* t = texture(o->tex[0]);
    int n = std::max(1, o->optI(K("NUM"), 0, 1));
    auto opt = [&](int i, uint32_t k) -> const std::vector<cell>* {
        auto it = o->itemOpts.find({i, k});
        if (it != o->itemOpts.end()) return &it->second;
        auto jt = o->opts.find(k);
        return jt != o->opts.end() ? &jt->second : nullptr;
    };
    auto F = [](const std::vector<cell>* v, int i, float def) { return v && (int)v->size() > i ? cellToF((*v)[i]) : def; };
    auto I = [](const std::vector<cell>* v, int i, int def) { return v && (int)v->size() > i ? (int)(*v)[i] : def; };
    auto pf = [&](uint32_t k, int i, float def) { return o->optF(k, i, def); };
    bool mgn = o->hasOpt(K("MGN")) || o->hasOpt(K("MGNT"));
    bool fdeg = o->optI(K("FDEG"), 0, 0) != 0;
    bool gour = o->hasOpt(K("COL4"));
    vec4 wc = o->worldColor();
    mat4 base = o->worldMatrix();
    for (int i = 0; i < n; i++) {
        int disp = I(opt(i, K("DISP")), 0, 1);
        if (!(disp & 1)) continue;
        const std::vector<cell>* colr = o->itemOpts.count({i, K("COLR")}) ? &o->itemOpts[{i, K("COLR")}] : nullptr;
        vec4 dif = colr ? vec4(F(colr, 0, 1), F(colr, 1, 1), F(colr, 2, 1), F(colr, 3, 1))
                        : vec4(pf(K("DIFF"), 0, 1), pf(K("DIFF"), 1, 1), pf(K("DIFF"), 2, 1), pf(K("DIFF"), 3, 1));
        int alph = I(opt(i, K("ALPH")), 0, 1);
        auto clip = opt(i, K("CLIP"));
        float gx = F(clip, 0, 0), gy = F(clip, 1, 0), gw = F(clip, 2, 1), gh = F(clip, 3, 1);
        auto crop = opt(i, K("CROP"));
        float cu = F(crop, 0, 0), cv = F(crop, 1, 0), cw = F(crop, 2, 1), ch = F(crop, 3, 1);
        if (disp & 0x10) { cu += cw; cw = -cw; }
        if (disp & 0x20) { cv += ch; ch = -ch; }
        auto pos = opt(i, K("POS"));
        auto scl = opt(i, K("SCAL"));
        mat4 m = vp * base * mat4::translate(F(pos, 0, 0), F(pos, 1, 0), F(pos, 2, 0)) *
                 mat4::scale(o->localScale.x * F(scl, 0, 1), o->localScale.y * F(scl, 1, 1), 1);
        float col[4] = {wc.x * dif.x, wc.y * dif.y, wc.z * dif.z, wc.w * dif.w * alpha};
        if (col[3] <= 0.001f) continue;
        // corner colours TL TR BL BR (bn vertex order TL BL TR BR reads COL4 through {0,2,1,3}), packed RGBA, 0xff = 1.0
        float cc[4][4];
        for (int k = 0; k < 4; k++) for (int j = 0; j < 4; j++) cc[k][j] = 1;
        if (gour && !mgn && !fdeg) {
            const int bnOrder[4] = {0, 2, 1, 3}, ours[4] = {0, 2, 1, 3}; // ours[bn vertex] = TL TR BL BR slot
            for (int vtx = 0; vtx < 4; vtx++) {
                int idx = bnOrder[vtx];
                if (disp & 0x10) idx ^= 2;
                if (disp & 0x20) idx ^= 1;
                uint32_t c4 = (uint32_t)o->optI(K("COL4"), idx, -1);
                for (int j = 0; j < 4; j++) cc[ours[vtx]][j] = ((c4 >> (8 * j)) & 0xff) / 255.0f;
            }
        }
        // one sub-quad: unit-quad coords (y down), pre-crop uvs, per-corner alpha multipliers
        auto emit = [&](float xa, float ya, float xb, float yb, float ua, float va, float ub, float vb, const float* ka, const float (*vc)[4]) {
            DrawItem d;
            d.mvp = m;
            d.tex = t ? t->id : 0;
            memcpy(d.color, col, sizeof col);
            float xs[2] = {xa, xb}, ys[2] = {ya, yb}, us[2] = {ua, ub}, vs[2] = {va, vb};
            for (int k = 0; k < 4; k++) {
                int cx = k & 1, cy = k >> 1;
                d.verts[k][0] = gx - 0.5f + (xs[cx] + 0.5f) * gw;
                d.verts[k][1] = gy - 0.5f + (ys[cy] + 0.5f) * gh;
                d.verts[k][2] = 0;
                d.uvs[k][0] = cu + us[cx] * cw;
                d.uvs[k][1] = cv + vs[cy] * ch;
                for (int j = 0; j < 4; j++) d.vcol[k][j] = vc ? vc[k][j] : 1;
                if (ka) d.vcol[k][3] *= ka[k];
            }
            d.blend = alph == 2 ? 1 : 0;
            d.depth = m.apply(vec4(0, 0, 0, 1)).w;
            out.push_back(d);
        };
        if (mgn) {
            float X[4] = {-0.5f, -0.5f + pf(K("MGN"), 0, 0), 0.5f - pf(K("MGN"), 1, 0), 0.5f};
            float Y[4] = {-0.5f, -0.5f + pf(K("MGN"), 2, 0), 0.5f - pf(K("MGN"), 3, 0), 0.5f};
            float U[4] = {0, pf(K("MGNT"), 0, 0), 1 - pf(K("MGNT"), 1, 0), 1};
            float V[4] = {0, pf(K("MGNT"), 2, 0), 1 - pf(K("MGNT"), 3, 0), 1};
            for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++)
                if (X[c + 1] > X[c] && Y[r + 1] > Y[r]) emit(X[c], Y[r], X[c + 1], Y[r + 1], U[c], V[r], U[c + 1], V[r + 1], nullptr, nullptr);
        } else if (fdeg) {
            // edge fade (bn builds the mesh once: 2 steps, 8 arc segments per corner, width 0.1): alpha rises as
            // sin(t*pi/2) over 0.1 inwards from the edge, with rounded corners (distance from the inner rectangle)
            const int N = 9;
            const float P[N + 1] = {-0.5f, -0.475f, -0.45f, -0.425f, -0.4f, 0.4f, 0.425f, 0.45f, 0.475f, 0.5f};
            auto fa = [](float x, float y) {
                float dx = std::max(0.0f, fabsf(x) - 0.4f), dy = std::max(0.0f, fabsf(y) - 0.4f);
                float t = 1 - std::min(1.0f, sqrtf(dx * dx + dy * dy) / 0.1f);
                return sinf(t * 1.5707964f);
            };
            for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) {
                float ka[4] = {fa(P[c], P[r]), fa(P[c + 1], P[r]), fa(P[c], P[r + 1]), fa(P[c + 1], P[r + 1])};
                if (ka[0] + ka[1] + ka[2] + ka[3] <= 0) continue;
                emit(P[c], P[r], P[c + 1], P[r + 1], P[c] + 0.5f, P[r] + 0.5f, P[c + 1] + 0.5f, P[r + 1] + 0.5f, ka, nullptr);
            }
        } else {
            emit(-0.5f, -0.5f, 0.5f, 0.5f, 0, 0, 1, 1, nullptr, gour ? cc : nullptr);
        }
    }
}

void Engine::collect(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha) {
    if (o->destroyed || !o->visible) return;
    bool drawSelf = o->type == ObjType::Plane || o->type == ObjType::Plane3x3 || o->type == ObjType::Label ||
                    o->type == ObjType::LabelShadow || o->type == ObjType::Textbox;
    if (o->type == ObjType::Cloud) collectCloud(o, vp, out, alpha);
    if (o->type == ObjType::Crystal) {
        // bn Crystal: unit cube (DefineShape vertex table, 6 strips of 4: pos, normal, uv), scaled by localScale.
        // TODO: refraction / gloss / hilight passes (render-to-texture in the original)
        static const float cube[24][5] = {
            {-.5f, .5f, -.5f, 0, 0}, {-.5f, .5f, .5f, 0, 1}, {.5f, .5f, -.5f, 1, 0}, {.5f, .5f, .5f, 1, 1},
            {-.5f, -.5f, .5f, 0, 0}, {-.5f, -.5f, -.5f, 0, 1}, {.5f, -.5f, .5f, 1, 0}, {.5f, -.5f, -.5f, 1, 1},
            {.5f, .5f, .5f, 0, 0}, {.5f, -.5f, .5f, 0, 1}, {.5f, .5f, -.5f, 1, 0}, {.5f, -.5f, -.5f, 1, 1},
            {-.5f, .5f, -.5f, 0, 0}, {-.5f, -.5f, -.5f, 0, 1}, {-.5f, .5f, .5f, 1, 0}, {-.5f, -.5f, .5f, 1, 1},
            {-.5f, .5f, .5f, 0, 0}, {-.5f, -.5f, .5f, 0, 1}, {.5f, .5f, .5f, 1, 0}, {.5f, -.5f, .5f, 1, 1},
            {.5f, .5f, -.5f, 0, 0}, {.5f, -.5f, -.5f, 0, 1}, {-.5f, .5f, -.5f, 1, 0}, {-.5f, -.5f, -.5f, 1, 1}};
        if (o->visible) {
            Texture* t = texture(o->tex[0]);
            // Crystal::GetFadeFactor: FADE option x parent alpha. The crystal's own colour alpha only
            // drives the hilight pass (selected item), drawn here as extra brightness.
            float fade = std::clamp(o->optF(K("FADE"), 0, 1.0f) * (o->scene && o->scene != o ? o->scene->color.w : 1.0f), 0.0f, 1.0f);
            float hilight = std::clamp(o->color.w, 0.0f, 1.0f);
            vec4 c = o->color;
            mat4 m = vp * o->worldMatrix() * mat4::scale(o->localScale.x, o->localScale.y, o->localScale.z);
            for (int f = 0; f < 6; f++) {
                DrawItem d;
                d.mvp = m;
                d.tex = t ? t->id : 0;
                d.color[0] = c.x; d.color[1] = c.y; d.color[2] = c.z;
                d.color[3] = fade * (0.55f + 0.45f * hilight) * alpha;
                vec4 ctr(0, 0, 0, 1);
                for (int k = 0; k < 4; k++) {
                    const float* v = cube[f * 4 + k];
                    d.verts[k][0] = v[0]; d.verts[k][1] = v[1]; d.verts[k][2] = v[2];
                    d.uvs[k][0] = v[3]; d.uvs[k][1] = v[4];
                    ctr.x += v[0] / 4; ctr.y += v[1] / 4; ctr.z += v[2] / 4;
                }
                d.blend = 1;
                d.depth = m.apply(ctr).w;
                if (d.color[3] > 0.001f) out.push_back(d);
            }
        }
    }
    if (drawSelf && (o->type == ObjType::Plane || o->type == ObjType::Plane3x3)) {
        collectPlane(o, vp, out, alpha);
    } else if (drawSelf) {
        bool isLabel = o->type == ObjType::Label || o->type == ObjType::LabelShadow || o->type == ObjType::Textbox;
        Texture* t = texture(o->tex[0]);
        DrawItem d;
        float sx = o->localScale.x, sy = o->localScale.y;
        float ax = 0, ay = 0; // anchor offset (quad centre relative to the object origin)
        if (isLabel) {
            float tw = 0, th = 0;
            t = texture(labelTexture(o, tw, th));
            // (SX64/SY64 are the LabelShadow drop-shadow offset in 1/64 px, not a scale)
            sx = tw * o->localScale.x; sy = th * o->localScale.y;
            int ha = o->optI(K("HALN"), 0, 0), va = o->optI(K("VALN"), 0, 0); // 0 left/top, 1 centre, 2 right/bottom
            ax = ha == 1 ? 0 : ha == 2 ? -sx / 2 : sx / 2;
            ay = va == 1 ? 0 : va == 2 ? -sy / 2 : sy / 2;
        }
        mat4 world = o->worldMatrix() * mat4::translate(ax, ay, 0) * mat4::scale(sx, sy, 1);
        d.mvp = vp * world;
        d.tex = t ? t->id : 0;
        vec4 c = o->worldColor();
        d.color[0] = c.x; d.color[1] = c.y; d.color[2] = c.z; d.color[3] = c.w * alpha;
        // unit quad; image top row (v=0) at the top of the screen (local -y, since bn's +y points down)
        float v[4][3] = {{-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {-0.5f, 0.5f, 0}, {0.5f, 0.5f, 0}};
        float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        if (o->hasOpt(K("CLIP"))) { // visible sub-rectangle (x, y, w, h) in 0..1 of the quad: clips geometry and UVs
            float cu = o->optF(K("CLIP"), 0), cv = o->optF(K("CLIP"), 1), cw = o->optF(K("CLIP"), 2, 1), ch = o->optF(K("CLIP"), 3, 1);
            for (int k = 0; k < 4; k++) {
                uv[k][0] = cu + uv[k][0] * cw; uv[k][1] = cv + uv[k][1] * ch;
                v[k][0] = uv[k][0] - 0.5f; v[k][1] = uv[k][1] - 0.5f;
            }
        }
        memcpy(d.verts, v, sizeof v); memcpy(d.uvs, uv, sizeof uv);
        int alph = o->optI(K("ALPH"), 0, 0);
        d.blend = (o->type == ObjType::Crystal || alph == 2) ? 1 : 0;
        vec4 cp = d.mvp.apply(vec4(0, 0, 0, 1));
        d.depth = cp.w;
        if (isLabel && o->hasOpt(K("COL4"))) { // packed RGBA (first corner); -1 = white
            uint32_t c4 = (uint32_t)o->optI(K("COL4"));
            d.color[0] *= (c4 & 0xff) / 255.0f; d.color[1] *= ((c4 >> 8) & 0xff) / 255.0f;
            d.color[2] *= ((c4 >> 16) & 0xff) / 255.0f; d.color[3] *= ((c4 >> 24) & 0xff) / 255.0f;
        }
        if (isLabel) d.tex = t ? t->id : 0;
        bool textOnly = isLabel && !t;
        if (o->type == ObjType::LabelShadow && !textOnly && d.color[3] > 0.001f) {
            // bn LabelShadow: the string drawn again first, offset by (SX64, SY64)/64 px, in the shadow colour
            // (SCL4, packed RGBA; default opaque black)
            uint32_t sc = o->hasOpt(K("SCL4")) ? (uint32_t)o->optI(K("SCL4")) : 0xff000000u;
            DrawItem s = d;
            float ox = o->optI(K("SX64"), 0, 64) / 64.0f, oy = o->optI(K("SY64"), 0, 64) / 64.0f;
            s.mvp = vp * o->worldMatrix() * mat4::translate(ax + ox, ay + oy, 0) * mat4::scale(sx, sy, 1);
            s.color[0] = (sc & 0xff) / 255.0f; s.color[1] = ((sc >> 8) & 0xff) / 255.0f; s.color[2] = ((sc >> 16) & 0xff) / 255.0f;
            s.color[3] = ((sc >> 24) & 0xff) / 255.0f * c.w * alpha;
            s.blend = 0;
            if (s.color[3] > 0.001f) out.push_back(s);
        }
        if (d.color[3] > 0.001f && !textOnly) out.push_back(d);
    }
    if (!o->childrenVisible) return;
    for (Object* c : o->children) collect(c, vp, out, alpha);
}

void Engine::buildDrawList(std::vector<DrawItem>& out, int viewW, int viewH) {
    out.clear();
    for (auto& wp : windows) {
        SceneWindow* w = wp.get();
        if (w->hidden) continue;
        // bn cameras look down +z with +y pointing down the screen; GL looks down -z with +y up.
        const mat4 toGL = mat4::scale(1, -1, -1);
        // The console shows its virtual screen as 4:3; a wider view keeps the height and shows more at
        // the sides (the vertical field of view stays, the horizontal one opens up).
        const float widen = viewW > 0 && viewH > 0 ? (float(viewW) / viewH) / (4.0f / 3.0f) : 1.0f;
        auto viewProj = [&](Object* cam) {
            float aspect = cam->vsW / cam->vsH * widen;
            float fovy = 2 * atanf((cam->vsH / 2) / cam->vsD);
            return mat4::perspective(fovy, aspect, cam->clipNear, cam->clipFar) * toGL * cam->worldMatrix().inverse();
        };
        for (Object* root : {w->scene, w->scene2d}) {
            Object* cam = root == w->scene ? w->camera : w->camera2d;
            size_t start = out.size();
            const float alpha = w->alpha * (w->mode == 1 ? bgFade : 1.0f);
            for (Object* c : root->children) collect(c, viewProj(cam), out, alpha);
            if (widen > 1.01f) {
                // Bands drawn the console's full width (the header, the rules above the button hints, a
                // full-screen image) are stretched to the wider screen's edges.
                // The rest of the page (bg.xml's sky aside, which the wider projection already fills)
                // is spread over more of the screen: what lies between the header and the button hints
                // is enlarged by `grow` about the screen's centre, and what sits in those bars keeps its
                // size but moves out by as much, so the bars' text stays in line with the page.
                const float edge = 0.98f / widen;
                const float grow = std::min(1 + 0.45f * (widen - 1), 0.92f * widen);
                const bool page = w->mode != 1;
                for (size_t i = start; i < out.size(); i++) {
                    DrawItem& d = out[i];
                    float lo = 1e9f, hi = -1e9f, ylo = 1e9f, yhi = -1e9f;
                    bool ok = true;
                    for (int k = 0; k < 4; k++) {
                        vec4 c = d.mvp.apply(vec4(d.verts[k][0], d.verts[k][1], d.verts[k][2], 1));
                        if (c.w <= 0.001f) { ok = false; break; }
                        lo = std::min(lo, c.x / c.w); hi = std::max(hi, c.x / c.w);
                        ylo = std::min(ylo, c.y / c.w); yhi = std::max(yhi, c.y / c.w);
                    }
                    if (root == w->scene2d && ok) {
                        if (lo <= -edge && hi >= edge) { d.mvp = mat4::scale(widen, 1, 1) * d.mvp; continue; }
                        // Parked just past the console's screen (a rule at x = 640), never seen on a TV.
                        if (lo >= edge || hi <= -edge) { d.color[3] = 0; continue; }
                    }
                    if (!page) continue;
                    if (root == w->scene2d && ok && (ylo >= 0.70f || yhi <= -0.70f)) {
                        float cx = (lo + hi) / 2;
                        d.mvp = mat4::translate(cx * (grow - 1), 0, 0) * d.mvp;
                    } else {
                        d.mvp = mat4::scale(grow, grow, 1) * d.mvp;
                    }
                }
                out.erase(std::remove_if(out.begin() + start, out.end(), [](const DrawItem& d) { return d.color[3] <= 0; }), out.end());
            }
            std::stable_sort(out.begin() + start, out.end(), [](const DrawItem& a, const DrawItem& b) { return a.depth > b.depth; });
        }
    }
}

} // namespace bn
