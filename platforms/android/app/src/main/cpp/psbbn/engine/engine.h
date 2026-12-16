// Reimplementation of the PSBBN "bn" engine's scene/script runtime.
// Names follow the original classes (SceneWindow, Object, Script) recovered from bn's symbols.
#pragma once
#include "amx.h"
#include "util.h"
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace bn {

// Option / user-data keys are 4-char codes stored little-endian (what the scripts' swapchars() yields).
constexpr uint32_t K(const char s[5]) { return (uint32_t)(uint8_t)s[0] | (uint32_t)(uint8_t)s[1] << 8 | (uint32_t)(uint8_t)s[2] << 16 | (uint32_t)(uint8_t)s[3] << 24; }
std::string keyName(uint32_t k);

constexpr uint32_t TEX_XOR = 0x89f974c3; // bn obfuscates texture ids handed to scripts

class Engine;
class SceneWindow;
class Script;
struct Animation;

enum class ObjType { Null, Scene, Camera, Plane, Plane3x3, Label, LabelShadow, Textbox, Edit, Prim, Model, Crystal, Cloud, Defocus, Hermite };
const char* objTypeName(ObjType t);

struct Texture {
    int id = 0;
    Image img;
    std::string source;
    int refs = 0;
    bool dirty = true;     // needs (re)upload by the renderer
    void* gpu = nullptr;   // renderer-owned
};

struct Object {
    int handle = 0;
    ObjType type = ObjType::Null;
    Object* parent = nullptr;
    std::vector<Object*> children;
    SceneWindow* win = nullptr;
    Object* scene = nullptr;     // owning Scene object (bn: Object+0x18)

    vec4 pos{0, 0, 0, 1}, prePos{0, 0, 0, 1};
    vec4 quat{0, 0, 0, 1};
    // bn's Object::LookAt builds right = forward x up, a mirrored basis in bn's y-down space; we keep a
    // proper quaternion and apply the mirror as a local x flip (needed so covers read correctly)
    bool mirrorX = false;
    vec4 scale{1, 1, 1, 1}, localScale{1, 1, 1, 1};
    vec4 color{1, 1, 1, 1};      // 0..1, bn's Object::SetColor(ffff)
    bool visible = true, childrenVisible = true;
    int tex[4] = {0, 0, 0, 0};   // texture ids per slot
    int texArg[4] = {0, 0, 0, 0};
    float zsortOffset = 0, zsortValue = 0; int zsortMode = 0;
    int suicideFrames = -1;
    bool destroyed = false;

    std::map<uint32_t, std::vector<cell>> opts;    // SetOptionI/F/P payloads (raw cells)
    std::map<uint32_t, std::string> sopts;         // SetOptionS
    std::map<std::pair<int, uint32_t>, std::vector<cell>> itemOpts;
    std::unordered_map<uint32_t, intptr_t> hook;   // bn Hook user data (SMAL=script, ANMP/ANMR/ANMS/ANMC=animations)
    std::vector<std::unique_ptr<Animation>> anims;

    // Camera
    float vsW = 640, vsH = 480, vsD = 500;          // virtual screen (bn Camera ctor defaults)
    float clipNear = 1, clipFar = 32768;
    vec4 bgColor{0, 0, 0, 1};
    bool is2D = false;                              // Disp2D scene

    // text (Label/Textbox)
    std::string text;
    // Cloud particles (bn Cloud: unit box [-1.5,1.5]x[-.5,.5]x[-.5,.5] scaled by localScale)
    struct Puff { vec4 pos, vel; float rgba[4]; float rnd[4]; bool white = false; };
    std::vector<Puff> puffs;   // Cloud: 100 coloured puffs then 50 white ones (Cloud(parent,100,50))
    vec4 cloudColorKey{-1, -1, -1, -1}; // colour the puff colours were last derived from (Cloud::InitColor)
    std::vector<vec4> nodes;   // Hermite path control points (InitNodeArray / SetNodePos)
    // rendered label text cache
    int textTex = 0; std::string textKey;

    mat4 localMatrix() const;
    mat4 worldMatrix() const;
    vec4 worldColor() const;
    bool effectiveVisible() const;
    int optI(uint32_t k, int idx = 0, int def = 0) const {
        auto it = opts.find(k); return (it != opts.end() && (int)it->second.size() > idx) ? it->second[idx] : def;
    }
    float optF(uint32_t k, int idx = 0, float def = 0) const {
        auto it = opts.find(k); return (it != opts.end() && (int)it->second.size() > idx) ? cellToF(it->second[idx]) : def;
    }
    bool hasOpt(uint32_t k) const { return opts.count(k) != 0; }
};

struct Message { cell a = 0, b = 0, c = 0, d = 0, e = 0; std::string str; bool isStr = false; };

// Async job state kept per script (bn stores these as Script user data).
struct ScriptJobs {
    // xmlLoad
    bool xmlPending = false; int xmlTarget = -1; std::string xmlArgs; std::string xmlUri; std::unique_ptr<XmlNode> xmlDoc;
    // image decode
    bool imgPending = false; int imgTex = 0; int imgW = 0, imgH = 0, imgOrgW = 0, imgOrgH = 0; int imgPotW = 0, imgPotH = 0; bool imgOk = false;
    std::vector<int> keptTex;
    // generic int list (listAddLast...)
    std::vector<cell> list;
    // database
    std::vector<std::vector<std::string>> rows; std::vector<std::string> cols; bool datOpen = false;
};

class Script {
public:
    Script(SceneWindow* w, Object* owner, const std::string& id, const std::string& entry, const std::string& args);
    bool ok() const { return ok_; }
    void run();                  // one scheduler slice (until sleep / finish)
    void post(const Message& m) { queue.push_back(m); }
    std::string arg(const std::string& key) const;

    Amx amx;
    SceneWindow* win;
    Object* owner;
    std::string id, entry, args;
    int state = 0;               // 0 not started, 1 running/sleeping, 2 finished, 3 terminated (bn: Script+0x88)
    std::deque<Message> queue;   // bn: Script+0xa0
    ScriptJobs jobs;
    int waitFrames = 0;
private:
    bool ok_ = false;
};

struct ResourceDef { std::string id, src, type, group; XmlNode* node = nullptr; };

class SceneWindow {
public:
    SceneWindow(Engine* e, const std::string& uri, const std::string& args, int mode);
    ~SceneWindow();
    bool load();
    void start();                // creates the main script
    Engine* engine;
    std::string uri, dir, name, args;
    int mode = 0;                // 0 main, 1 bg, 2 fg, 3 modal
    std::unique_ptr<XmlNode> doc;
    XmlNode* resource = nullptr;
    std::map<std::string, ResourceDef> scripts, images, links;
    Object* scene = nullptr;     // 3D scene root
    Object* camera = nullptr;
    Object* scene2d = nullptr;   // Disp2D scene root
    Object* camera2d = nullptr;
    std::vector<std::unique_ptr<Script>> scriptList;
    int screenW = 640, screenH = 480;
    float alpha = 1, targetAlpha = 1;
    bool hidden = false, closing = false;
    // DOM node handles (bn XmlTagTable)
    std::vector<XmlNode*> nodeTable;
    int nodeHandle(XmlNode* n);
    XmlNode* node(int h) const { return (h > 0 && h <= (int)nodeTable.size()) ? nodeTable[h - 1] : nullptr; }
    std::string fullPath(const std::string& rel) const; // SceneWindow::MakeFullPath -> "file:/opt0/..."
};

struct DrawItem {
    mat4 mvp;
    int tex = 0;                 // 0 = untextured
    float color[4];
    float verts[4][3];           // quad corners (object space), TL TR BL BR
    float uvs[4][2];
    float vcol[4][4] = {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}; // per-corner colour multiplier (gouraud)
    int blend = 0;               // 0 alpha, 1 additive
    float depth = 0;
};

struct PadState { uint32_t buttons = 0; int lx = 128, ly = 128, rx = 128, ry = 128; };
// bn/PS2 pad bits (libpad, active-high here)
enum PadBit : uint32_t {
    PAD_SELECT = 0x0001, PAD_L3 = 0x0002, PAD_R3 = 0x0004, PAD_START = 0x0008, PAD_UP = 0x0010, PAD_RIGHT = 0x0020,
    PAD_DOWN = 0x0040, PAD_LEFT = 0x0080, PAD_L2 = 0x0100, PAD_R2 = 0x0200, PAD_L1 = 0x0400, PAD_R1 = 0x0800,
    PAD_TRIANGLE = 0x1000, PAD_CIRCLE = 0x2000, PAD_CROSS = 0x4000, PAD_SQUARE = 0x8000,
};

// Platform hooks (filled by Android / host).
// A game found by the ROM-folder scanner (engine/library.cpp).
struct GameEntry {
    std::string title, path, uri; // uri: pseudo HDD-app "pfs:/PP.ROMnnnn" used inside the PSBBN scripts
    std::string cover;            // optional cover image found next to the ROM (shown as jkt_001.png)
    int platform = 2;             // 1 = PS1 (ARMSX1), 2 = PS2 (ARMSX2)
    long long mtime = 0;
};
std::vector<GameEntry> scanGameLibrary(const std::vector<std::string>& roots);

struct Platform {
    std::function<void(const std::string& cmd, const std::vector<std::string>& args)> systemCommand;
    std::function<bool(const std::string& text, int sizePx, uint32_t rgba, Image& out)> renderText;
    std::function<void(int se)> playSe;
    std::function<void(int bgm, bool play)> bgm;
    // start a game in the external emulator (ARMSX2 for PS2, ARMSX1 for PS1); false if it could not
    std::function<bool(const GameEntry& game)> launchGame;
    // A frontend embedding the engine can retarget the scripts without changing the user's files:
    // patchXml sees each window's document after it is parsed (to relabel TEXT entries), and
    // onScriptMessage sees every SendMessage (window file, sending script's id, message); true
    // swallows the message.
    std::function<void(const std::string& windowName, XmlNode& root)> patchXml;
    std::function<bool(const std::string& windowName, const std::string& scriptId, const Message& m)> onScriptMessage;
};

bool renderTextImage(const std::vector<std::string>& fontPaths, const std::string& text, float px, Image& out, int over = 1, float pitch = 0);
void setBnFonts(std::vector<std::vector<uint8_t>> fonts);

class Engine {
public:
    bool init(const std::string& assetRoot, std::string* err = nullptr);
    bool openWindow(const std::string& uri, int mode, const std::string& args = "");
    void tick(double dt);                              // advance one frame (scripts + animations)
    void buildDrawList(std::vector<DrawItem>& out, int viewW, int viewH);

    Vfs vfs;
    Platform platform;
    struct NavRequest { std::string uri, args; int mode; };
    std::vector<NavRequest> pendingNav;  // window loads requested by scripts, applied at the end of tick
    PadState pad, prevPad;
    // per-frame derived pad state (bn myPad: +0xdc held, +0xde pressed, +0xe0 repeat, +0xe2 released)
    uint32_t padHeld = 0, prevHeld = 0, padPressed = 0, padReleased = 0, padRepeat = 0; int padHoldFrames = 0;
    bool swapEnter = true; // SystemOptions::s_padEnter: Western layout, Cross confirms (scripts expect Circle)
    int frame = 0;
    double time = 0;
    std::vector<std::unique_ptr<SceneWindow>> windows;  // draw order: bg, main, fg, modal
    std::map<std::string, std::string> variables;      // aval*
    std::map<int, int> systemParams;
    std::map<int, std::string> systemParamStr;
    bool traceNatives = false;
    std::string focusedGameUri; // the Collection's focused game (its sce_game uri), as game.xml reads it
    float bgFade = 1;       // extra fade on the bg window (the nebula): the frontend brings it up in the start-up
    float timerBoost = 1;   // how fast the main window's animations run: the frontend raises it while the covers are scrolled
    std::set<std::string> unimplementedSeen;

    // objects
    Object* create(ObjType t, Object* parent, SceneWindow* w);
    Object* get(int h) const { auto it = objects.find(h); return it == objects.end() || it->second->destroyed ? nullptr : it->second.get(); }
    void destroy(Object* o);

    // textures
    int loadTexture(const std::string& uri, const std::string& baseDir, int* w = nullptr, int* h = nullptr);
    int addTexture(Image&& img, const std::string& source);
    Texture* texture(int id) { auto it = textures.find(id); return it == textures.end() ? nullptr : it->second.get(); }
    std::map<int, std::unique_ptr<Texture>> textures;
    int builtinTexture(int n);
    // game library -> sce_game rows
    std::vector<GameEntry> library;
    std::vector<std::vector<std::string>> gameTable, gameExtraRows;
    void setGameLibrary(std::vector<GameEntry> games);
    const GameEntry* gameByUri(const std::string& uri) const;
    bool execSql(const std::string& sql, std::vector<std::vector<std::string>>& rows);
    std::string bootArgs[8];               // err10022 slots (base64 of the "encrypted" argv)
    std::vector<std::string> bootPlain;    // plaintext handed to err10021 (bnBootDes) since err10020
    void ensureFonts();                   // decrypts bn's .PST fonts from the imported files, once
    bool fontsTried = false;
    std::vector<std::string> fontPaths;   // system TrueType fallback for labels (set by platform)
    int labelTexture(Object* o, float& w, float& h);
    int cloudTexture();          // /opt0/bn/data/tex/cloud_pattern_0000.raw (256x256 RGBA)
    const std::vector<uint8_t>& cloudLut(); // Cloud RAYM 3 noise table, read from the user's /opt0/bn/bn
    std::vector<uint8_t> cloudLutData; bool cloudLutTried = false;
    // glibc rand() (TYPE_3 additive feedback), never seeded by bn, so seed 1: bn draws every random number from it
    // (Cloud puff placement and colours, the script random native), which makes the nebula layout deterministic.
    struct GlibcRand {   // glibc random_r TYPE_3: 31-word state, front pointer 3 ahead of the rear one
        uint32_t st[31]; int f = 3, r = 0; bool init = false;
        int32_t next() {
            if (!init) {
                init = true;
                int32_t w = 1; st[0] = 1;
                for (int k = 1; k < 31; k++) {
                    int32_t hi = w / 127773, lo = w % 127773;
                    w = 16807 * lo - 2836 * hi;
                    if (w < 0) w += 2147483647;
                    st[k] = (uint32_t)w;
                }
                f = 3; r = 0;
                for (int k = 0; k < 310; k++) step();
            }
            return step();
        }
        int32_t step() {
            st[f] += st[r];
            int32_t out = (int32_t)((st[f] >> 1) & 0x7fffffff);
            f = (f + 1) % 31; r = (r + 1) % 31;
            return out;
        }
    } crand;
    int bnRand() { return crand.next(); }
    void cloudInitPuffs(Object* o);
    int cloudFrame = 0;          // Cloud::DrawThis global frame counter (0x5b3c)
    void collectPlane(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha);
    void collectCloud(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha);

    void registerNatives(Script& s);
private:
    std::unordered_map<int, std::unique_ptr<Object>> objects;
    int nextHandle = 1, nextTex = 1;
    std::map<std::string, int> texCache;
    void tickObject(Object* o, double dt);
    void collect(Object* o, const mat4& vp, std::vector<DrawItem>& out, float alpha);
    friend class SceneWindow;
};

struct Animation {
    uint32_t kind;              // ANMP, ANMR (rotation/quat), ANMS, ANMC, ANMT
    vec4 from, to, p0, p1;      // p0/p1: hermite tangents
    float duration = 1, t = 0, delay = 0;
    // bn easing function (Animation::DoFunc): 1 linear, 2 slower (sqrt), 3 faster (square),
    // 4 interpolate (smoothstep), 5 anguler (sine), 6 exponent (eases out a fixed share per frame)
    int mode = 0;
    int state = 0;              // 0 running, 1 finished
    float value = 0;            // current eased value, 0..1 (bn Animation::GetCurrValue)
    float k = 1;                // exponent: share of the remaining distance covered per frame
    float acc = 0;              // exponent: time not yet stepped, in seconds
    static constexpr float kFrame = 1.0f / 60;   // bn steps its animations once per 60 Hz frame
    static float finishEps;     // an exponent ends this close to 1 (0: at 1 exactly, as bn does)
    void init(float durMs, float delayMs, int func);
    float step(float dt);       // advance the timer (bn Animation::DoTimer); returns the value
    bool hermite = false, euler = false;
    bool apply(Object* o, float dt);
};

} // namespace bn
