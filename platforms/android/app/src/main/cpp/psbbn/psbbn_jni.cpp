// PSBBN frontend for PS2 Mode: the PSBBN engine (engine/, shared with the standalone launcher in
// psbbn-android) drawn into PS2 Mode's GLSurfaceView, with ARMSX2's games, covers and screens.
// Kotlin side: com.armsx2.ui.ps2.psbbn (PsbbnNative's externals, PsbbnBridge's callbacks).
#include <jni.h>
#include <GLES3/gl3.h>
#include <time.h>
#include <mutex>
#include <memory>
#include <unordered_map>
#include "engine.h"
#include "armsx2_frontend.h"
#include "log.h"

using namespace bn;

namespace {

JavaVM* gVm = nullptr;
jclass gBridge = nullptr; // com.armsx2.ui.ps2.psbbn.PsbbnBridge (global ref)

JNIEnv* env() {
    JNIEnv* e = nullptr;
    if (gVm->GetEnv((void**)&e, JNI_VERSION_1_6) != JNI_OK) gVm->AttachCurrentThread(&e, nullptr);
    return e;
}

void callVoid(const char* name) {
    JNIEnv* e = env();
    jmethodID m = e->GetStaticMethodID(gBridge, name, "()V");
    if (m) e->CallStaticVoidMethod(gBridge, m);
    if (e->ExceptionCheck()) { e->ExceptionDescribe(); e->ExceptionClear(); }
}

// PNG/JPEG through Android's BitmapFactory (PS2 Mode runs from API 26; AImageDecoder is 30+).
bool javaDecode(const std::vector<uint8_t>& d, Image& out) {
    JNIEnv* e = env();
    jmethodID m = e->GetStaticMethodID(gBridge, "decodeImage", "([B)[I");
    if (!m) { e->ExceptionClear(); return false; }
    jbyteArray in = e->NewByteArray((jsize)d.size());
    e->SetByteArrayRegion(in, 0, (jsize)d.size(), (const jbyte*)d.data());
    auto res = (jintArray)e->CallStaticObjectMethod(gBridge, m, in);
    e->DeleteLocalRef(in);
    if (e->ExceptionCheck()) { e->ExceptionDescribe(); e->ExceptionClear(); return false; }
    if (!res) return false;
    jsize n = e->GetArrayLength(res);
    jint* p = e->GetIntArrayElements(res, nullptr);
    bool ok = n >= 2 && p[0] > 0 && p[1] > 0 && n == 2 + p[0] * p[1];
    if (ok) {
        out.w = p[0]; out.h = p[1];
        out.rgba.resize((size_t)out.w * out.h * 4);
        for (int i = 0; i < out.w * out.h; i++) { // ARGB_8888 ints -> RGBA bytes
            uint32_t c = (uint32_t)p[2 + i];
            out.rgba[i * 4 + 0] = (c >> 16) & 0xff;
            out.rgba[i * 4 + 1] = (c >> 8) & 0xff;
            out.rgba[i * 4 + 2] = c & 0xff;
            out.rgba[i * 4 + 3] = c >> 24;
        }
    }
    e->ReleaseIntArrayElements(res, p, JNI_ABORT);
    e->DeleteLocalRef(res);
    return ok;
}

const char* kVS = R"(#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec2 aUv;
layout(location=2) in vec4 aCol;
uniform mat4 uMvp;
out vec2 vUv;
out vec4 vCol;
void main() { vUv = aUv; vCol = aCol; gl_Position = uMvp * vec4(aPos, 1.0); }
)";
const char* kFS = R"(#version 300 es
precision mediump float;
in vec2 vUv;
in vec4 vCol;
uniform sampler2D uTex;
uniform vec4 uColor;
uniform float uAdd;
out vec4 o;
void main() {
    // GS modulate: colour clamps at full intensity, alpha does not; additive draws are premultiplied.
    vec4 t = texture(uTex, vUv);
    vec3 c = min(t.rgb * uColor.rgb * vCol.rgb, vec3(1.0));
    float a = t.a * uColor.a * vCol.a;
    o = uAdd > 0.5 ? vec4(c * a, 1.0) : vec4(c, min(a, 1.0));
}
)";

struct Gfx {
    GLuint prog = 0, vbo = 0, vao = 0, white = 0;
    GLint uMvp = -1, uColor = -1, uTex = -1, uAdd = -1;
    std::unordered_map<int, GLuint> tex; // engine texture id -> GL name, in the current context
};

// One engine for the process: PS2 Mode's view is taken down by a game and comes back after it;
// the Game Collection carries on where it was.
struct State {
    std::mutex mu;
    Engine e;
    Armsx2Frontend front;
    bool started = false, failed = false, launched = false;
    std::string err;
    Gfx g;
    uint32_t latched = 0;
    double last = 0;
    double carry = 0;   // ticks owed, in fractions of a 60 Hz frame
    std::vector<GameEntry> pendingGames; bool gamesPending = false;
};
State* S = nullptr;

double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, nullptr, log); LOGE("shader: %s", log); }
    return s;
}

void gfxInit(Gfx& g) {
    g = Gfx{}; // a new context: every GL name of the old one is gone
    g.prog = glCreateProgram();
    glAttachShader(g.prog, compile(GL_VERTEX_SHADER, kVS));
    glAttachShader(g.prog, compile(GL_FRAGMENT_SHADER, kFS));
    glLinkProgram(g.prog);
    g.uMvp = glGetUniformLocation(g.prog, "uMvp");
    g.uColor = glGetUniformLocation(g.prog, "uColor");
    g.uAdd = glGetUniformLocation(g.prog, "uAdd");
    g.uTex = glGetUniformLocation(g.prog, "uTex");
    glGenVertexArrays(1, &g.vao); glBindVertexArray(g.vao);
    glGenBuffers(1, &g.vbo); glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glBufferData(GL_ARRAY_BUFFER, 4 * 9 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 36, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 36, (void*)12);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 36, (void*)20);
    uint32_t px = 0xffffffff;
    glGenTextures(1, &g.white); glBindTexture(GL_TEXTURE_2D, g.white);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
}

GLuint glTex(int id) {
    Texture* t = S->e.texture(id);
    if (!t || !t->img.w) return S->g.white;
    GLuint& gl = S->g.tex[id];
    if (!gl) { glGenTextures(1, &gl); t->dirty = true; }
    glBindTexture(GL_TEXTURE_2D, gl);
    if (t->dirty) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t->img.w, t->img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t->img.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        t->dirty = false;
    }
    return gl;
}

void draw(int w, int h) {
    Gfx& g = S->g;
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!S->started) return;
    // The whole screen: wider than 4:3, the engine opens the view up at the sides (a band across a
    // narrower screen keeps the console's 4:3).
    int vw = w, vh = h;
    if (vw * 3 < vh * 4) { vh = w * 3 / 4; }
    glViewport((w - vw) / 2, (h - vh) / 2, vw, vh);
    std::vector<DrawItem> items;
    S->e.buildDrawList(items, vw, vh);
    S->front.adjustDraw(S->e, items);
    glUseProgram(g.prog);
    glBindVertexArray(g.vao);
    glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(g.uTex, 0);
    glEnable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    for (auto& d : items) {
        float v[4][9];
        for (int k = 0; k < 4; k++) {
            v[k][0] = d.verts[k][0]; v[k][1] = d.verts[k][1]; v[k][2] = d.verts[k][2];
            v[k][3] = d.uvs[k][0]; v[k][4] = d.uvs[k][1];
            for (int j = 0; j < 4; j++) v[k][5 + j] = d.vcol[k][j];
        }
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
        glBindTexture(GL_TEXTURE_2D, glTex(d.tex));
        glUniform1f(g.uAdd, d.blend == 1 ? 1.0f : 0.0f);
        if (d.blend == 1) glBlendFunc(GL_ONE, GL_ONE);
        else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glUniformMatrix4fv(g.uMvp, 1, GL_FALSE, d.mvp.m);
        glUniform4fv(g.uColor, 1, d.color);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
}

std::string jstr(JNIEnv* e, jstring s) {
    if (!s) return "";
    const char* c = e->GetStringUTFChars(s, nullptr);
    std::string out(c);
    e->ReleaseStringUTFChars(s, c);
    return out;
}

} // namespace

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    gVm = vm;
    JNIEnv* e = env();
    jclass c = e->FindClass("com/armsx2/ui/ps2/psbbn/PsbbnBridge");
    if (!c) { e->ExceptionClear(); LOGE("PsbbnBridge missing"); return JNI_VERSION_1_6; }
    gBridge = (jclass)e->NewGlobalRef(c);
    S = new State();
    return JNI_VERSION_1_6;
}

// The user's PSBBN files under root (opt0/bn/...): true when the Game Collection could be loaded.
JNIEXPORT jboolean JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_start(JNIEnv* e, jclass, jstring jroot) {
    std::lock_guard<std::mutex> lk(S->mu);
    if (S->started) return JNI_TRUE;
    if (S->failed) return JNI_FALSE;
    std::string root = jstr(e, jroot);
    platformDecodeImage = javaDecode;
    S->front.openBrowser = [] { callVoid("openBrowser"); };
    S->front.openSystemConfig = [] { callVoid("openSystemConfig"); };
    S->front.install(S->e);
    // The last game in focus, beside the PSBBN folder (an import replaces that folder).
    {
        std::string dir = root;
        while (!dir.empty() && dir.back() == '/') dir.pop_back();
        size_t slash = dir.find_last_of('/');
        S->front.stateFile = (slash == std::string::npos ? dir : dir.substr(0, slash)) + "/psbbn-last-game.txt";
        S->front.loadLastGame();
    }
    S->e.platform.systemCommand = [](const std::string& c, const std::vector<std::string>& a) {
        LOGI("SystemCommand %s (%zu args)", c.c_str(), a.size());
    };
    // PSBBN's effects (sndSePlay); its music is PS2 Mode's to play (PsbbnSound), so bgm is not hooked.
    S->e.platform.playSe = [](int n) {
        JNIEnv* je = env();
        static jmethodID m = je->GetStaticMethodID(gBridge, "playSe", "(I)V");
        if (!m) { je->ExceptionClear(); return; }
        je->CallStaticVoidMethod(gBridge, m, (jint)n);
        if (je->ExceptionCheck()) { je->ExceptionDescribe(); je->ExceptionClear(); }
    };
    S->e.platform.launchGame = [](const GameEntry& g) {
        JNIEnv* je = env();
        jmethodID m = je->GetStaticMethodID(gBridge, "launch", "(Ljava/lang/String;)Z");
        if (!m) { je->ExceptionClear(); return false; }
        jstring id = je->NewStringUTF(g.path.c_str());
        bool ok = je->CallStaticBooleanMethod(gBridge, m, id);
        if (je->ExceptionCheck()) { je->ExceptionDescribe(); je->ExceptionClear(); ok = false; }
        je->DeleteLocalRef(id);
        if (ok) S->launched = true;
        else S->e.pendingNav.push_back({"file:/opt0/bn/script/game/game.xml", "", 0}); // leave the boot screen
        return ok;
    };
    S->e.fontPaths = {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/NotoSansCJK-Regular.ttc", "/system/fonts/DroidSans.ttf"};
    if (S->gamesPending) { S->e.setGameLibrary(std::move(S->pendingGames)); S->gamesPending = false; }
    if (!S->e.init(root, &S->err)) { LOGE("PSBBN: %s", S->err.c_str()); S->failed = true; return JNI_FALSE; }
    if (!S->e.vfs.exists("file:/opt0/bn/script/top.xml")) { LOGE("PSBBN: no top.xml under %s", root.c_str()); S->failed = true; return JNI_FALSE; }
    // PSBBN's start-up (the frontend opens bg, fg and top.xml in turn), then the Game Collection: PS2
    // Mode is a games frontend (Circle still reaches the top menu).
    S->front.startIntro(S->e);
    S->started = true;
    S->last = now();
    return JNI_TRUE;
}

// ARMSX2's PS2 games: ids (the GameInfo's uri, handed back on launch), titles, cover files ("" for none).
JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_setGames(JNIEnv* e, jclass, jobjectArray ids, jobjectArray titles, jobjectArray covers, jlongArray played) {
    std::vector<GameEntry> games;
    jsize n = e->GetArrayLength(ids);
    jlong* t = played ? e->GetLongArrayElements(played, nullptr) : nullptr;
    for (jsize i = 0; i < n; i++) {
        GameEntry g;
        auto id = (jstring)e->GetObjectArrayElement(ids, i);
        auto title = (jstring)e->GetObjectArrayElement(titles, i);
        auto cover = (jstring)e->GetObjectArrayElement(covers, i);
        g.path = jstr(e, id); g.title = jstr(e, title); g.cover = jstr(e, cover);
        g.platform = 2;
        g.mtime = t ? t[i] : 0;
        e->DeleteLocalRef(id); e->DeleteLocalRef(title); e->DeleteLocalRef(cover);
        games.push_back(std::move(g));
    }
    if (t) e->ReleaseLongArrayElements(played, t, JNI_ABORT);
    std::lock_guard<std::mutex> lk(S->mu);
    S->pendingGames = std::move(games);
    S->gamesPending = true;
}

JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_surfaceCreated(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(S->mu);
    gfxInit(S->g);
    S->last = now();
    if (S->launched) { // back from a game: the boot screen left game.amx waiting, reopen the collection
        S->launched = false;
        S->e.pendingNav.push_back({"file:/opt0/bn/script/game/game.xml", "", 0});
    }
}

JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_frame(JNIEnv*, jclass, jint w, jint h) {
    std::lock_guard<std::mutex> lk(S->mu);
    if (S->started) {
        if (S->gamesPending) {
            // A new list while the Collection is up: it is opened again, as the scripts read the list once.
            bool changed = S->pendingGames.size() != S->e.library.size();
            for (size_t i = 0; !changed && i < S->pendingGames.size(); i++)
                changed = S->pendingGames[i].path != S->e.library[i].path || S->pendingGames[i].cover != S->e.library[i].cover;
            S->e.setGameLibrary(std::move(S->pendingGames));
            S->gamesPending = false;
            if (changed && S->front.inCollection(S->e)) {
                LOGI("game list changed (%zu): reopening the Collection", S->e.library.size());
                S->e.pendingNav.push_back({"file:/opt0/bn/script/game/game.xml", "", 0});
            }
        }
        double t = now(), dt = t - S->last;
        if (dt > 0.25) dt = 0.25;
        // bn ticks at 60 Hz: on a faster display (the RP6's 120 Hz) some frames only redraw, and the
        // time left over carries to the next frame.
        S->carry += dt * 60;
        int steps = (int)S->carry;
        S->carry -= steps;
        S->last = t;
        for (int i = 0; i < steps; i++) {
            S->e.pad.buttons = S->front.filterPad(S->e, S->latched); // a press is held for one tick
            S->latched = 0;
            bool hold = S->front.holding();   // the start-up's black: the engine waits
            S->front.tick(S->e);
            if (!hold) S->e.tick(1.0 / 60);
        }
    }
    draw(w, h);
}

// A PS2 button pressed (PadState bits as the scripts read them).
JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_press(JNIEnv*, jclass, jint bits) {
    std::lock_guard<std::mutex> lk(S->mu);
    S->latched |= (uint32_t)bits;
}

// Back from one of PS2 Mode's screens (the Browser, System Configuration).
// PS2 Mode entered again: PSBBN starts over, its start-up and all.
JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_replayIntro(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(S->mu);
    if (!S->started) return;
    S->launched = false;
    S->front.startIntro(S->e);
    S->last = now();
}

JNIEXPORT void JNICALL Java_com_armsx2_ui_ps2_psbbn_PsbbnNative_returned(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(S->mu);
    S->front.returnFromScreen(S->e);
    S->last = now();
}

} // extern "C"
