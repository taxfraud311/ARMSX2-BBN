// Native functions exposed to PSBBN's AMX scripts. Argument layouts come from the decompiled
// handlers in decomp/natives (params[0] = byte count, params[1..] = args).
#include "engine.h"
#include "log.h"
#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <ctime>

namespace bn {

namespace {

struct Ctx {
    Engine& e; Script& s; Amx& amx; const cell* p;
    int argc() const { return p[0] / 4; }
    cell i(int n) const { return n <= argc() ? p[n] : 0; }
    float f(int n) const { return cellToF(i(n)); }
    std::string str(int n) const { return n <= argc() ? amx.getString(p[n]) : ""; }
    cell* ref(int n) const { return n <= argc() ? amx.addr(p[n]) : nullptr; }
    void setI(int n, cell v) const { if (cell* r = ref(n)) *r = v; }
    void setF(int n, float v) const { if (cell* r = ref(n)) *r = fToCell(v); }
    // bn writes strings packed (amx_SetString(..., pack=1)); size args are in cells when given
    void setStr(int n, const std::string& v, int maxCells) const { if (n <= argc()) amx.setString(p[n], v, true, maxCells > 0 ? maxCells : 1024); }
    Object* self() const { return e.get((int)amx.userData[K("HOBJ")]); }
    // bn: object argument 0 means "the script's own object"
    Object* obj(int n) const { cell h = i(n); return h ? e.get(h) : self(); }
    Object* objOrNull(int n) const { cell h = i(n); return h ? e.get(h) : nullptr; }
};

using Fn = cell (*)(Ctx&);
std::unordered_map<std::string, Fn>& table() { static std::unordered_map<std::string, Fn> t; return t; }
struct Reg { Reg(const char* n, Fn f) { table()[n] = f; } };
#define NATIVE(name) static cell n_##name(Ctx& c); static Reg r_##name(#name, n_##name); static cell n_##name(Ctx& c)

// printf-style formatting with AMX arguments (%d %s %f %x %c), args passed by reference.
std::string format(Ctx& c, const std::string& fmt, int first) {
    std::string out; int a = first;
    for (size_t k = 0; k < fmt.size(); k++) {
        if (fmt[k] != '%') { out += fmt[k]; continue; }
        size_t j = k + 1;
        while (j < fmt.size() && strchr("-+ #0123456789.", fmt[j])) j++;
        if (j >= fmt.size()) break;
        std::string spec = fmt.substr(k, j - k + 1);
        char conv = fmt[j];
        char buf[512];
        if (conv == '%') { out += '%'; }
        else if (conv == 's') { snprintf(buf, sizeof buf, spec.c_str(), c.str(a++).c_str()); out += buf; }
        else if (conv == 'f' || conv == 'g' || conv == 'e') { cell* r = c.ref(a++); snprintf(buf, sizeof buf, spec.c_str(), r ? cellToF(*r) : 0.0); out += buf; }
        else { cell* r = c.ref(a++); snprintf(buf, sizeof buf, spec.c_str(), r ? *r : 0); out += buf; }
        k = j;
    }
    return out;
}

void cancelAnim(Object* o, uint32_t kind) {
    o->anims.erase(std::remove_if(o->anims.begin(), o->anims.end(), [&](auto& a) { return a->kind == kind; }), o->anims.end());
}
Animation* addAnim(Object* o, uint32_t kind, float durMs, float delayMs, int func) {
    cancelAnim(o, kind);
    auto a = std::make_unique<Animation>();
    a->kind = kind; a->init(durMs, delayMs, func);
    o->anims.push_back(std::move(a));
    return o->anims.back().get();
}
Animation* findAnim(Object* o, uint32_t kind) {
    for (auto& a : o->anims) if (a->kind == kind) return a.get();
    return nullptr;
}

// Position of `o` expressed relative to `ref` (nullptr = parent space).
// Root scene of an object (Scene or the window's Disp2D scene).
static Object* rootOf(Object* o) { while (o->parent) o = o->parent; return o; }
// World position of a point; Disp2D points are lifted into the window's 3D camera space
// (pixel (W/2,H/2,0) = centre of the virtual screen, vsD in front of the camera; +y down).
static vec4 worldPoint(Object* o, vec4 local, bool to3D) {
    vec4 p = o->worldMatrix().apply(local);
    SceneWindow* w = o->win;
    if (to3D && w && rootOf(o) == w->scene2d && w->camera) {
        Object* cam = w->camera;
        vec4 cl(p.x - w->screenW / 2.0f, p.y - w->screenH / 2.0f, cam->vsD + p.z, 1);
        p = cam->worldMatrix().apply(cl);
    }
    return p;
}
vec4 posIn(Object* o, Object* ref) {
    if (!ref || ref == o->parent) return o->pos;
    bool refIs2D = ref->win && rootOf(ref) == ref->win->scene2d;
    vec4 w = worldPoint(o, vec4(0, 0, 0, 1), !refIs2D);
    return ref->worldMatrix().inverse().apply(w);
}
void setPosIn(Object* o, vec4 v, Object* ref) {
    v.w = 1;
    if (ref && ref != o->parent) {
        // A 2D-display (Disp2D) reference places 3D objects at that screen position on the camera's
        // virtual screen plane, e.g. game.xml's device image under the album camera.
        bool refIs2D = ref->win && rootOf(ref) == ref->win->scene2d;
        bool objIs2D = o->win && rootOf(o) == o->win->scene2d;
        vec4 w = worldPoint(ref, v, refIs2D && !objIs2D);
        mat4 pm = o->parent ? o->parent->worldMatrix() : mat4::identity();
        v = pm.inverse().apply(w);
    }
    o->pos = v; o->pos.w = 1;
}

Object* createObj(Ctx& c, ObjType t) {
    Object* parent = c.obj(1);
    if (!parent) { c.amx.raise(AMX_ERR_NATIVE); return nullptr; }
    Object* o = c.e.create(t, parent, parent->win);
    if (c.e.traceNatives) LOGI("  create %s #%d under #%d", objTypeName(t), o->handle, parent->handle);
    return o;
}

} // namespace

// ================= objects =================
NATIVE(Self) { return c.amx.userData[K("HOBJ")]; }
NATIVE(Parent) { Object* o = c.obj(1); return o && o->parent ? o->parent->handle : 0; }
NATIVE(Scene) { Object* o = c.obj(1); return o && o->scene ? o->scene->handle : 0; }
NATIVE(Camera) {
    Object* o = c.obj(1);
    if (!o) return 0;
    if (o->scene && o->scene->is2D) return o->win->camera2d->handle;
    return o->win->camera->handle;
}
NATIVE(Disp2D) { Object* o = c.obj(1); return o ? o->win->scene2d->handle : 0; }
NATIVE(IsValidObject) { return c.e.get(c.i(1)) ? 1 : 0; }
NATIVE(CreateNull) { Object* o = createObj(c, ObjType::Null); return o ? o->handle : 0; }
NATIVE(CreatePlane) { Object* o = createObj(c, ObjType::Plane); return o ? o->handle : 0; }
NATIVE(CreatePlane3x3) { Object* o = createObj(c, ObjType::Plane3x3); return o ? o->handle : 0; }
NATIVE(CreateLabel) { Object* o = createObj(c, ObjType::Label); return o ? o->handle : 0; }
NATIVE(CreateLabelShadow) { Object* o = createObj(c, ObjType::LabelShadow); return o ? o->handle : 0; }
NATIVE(CreateTextbox) { Object* o = createObj(c, ObjType::Textbox); return o ? o->handle : 0; }
NATIVE(CreateEdit) { Object* o = createObj(c, ObjType::Edit); return o ? o->handle : 0; }
NATIVE(CreateEditML) { Object* o = createObj(c, ObjType::Edit); return o ? o->handle : 0; }
NATIVE(CreatePrim) { Object* o = createObj(c, ObjType::Prim); return o ? o->handle : 0; }
NATIVE(CreateModel) { Object* o = createObj(c, ObjType::Model); return o ? o->handle : 0; }
NATIVE(CreateCrystal) { Object* o = createObj(c, ObjType::Crystal); return o ? o->handle : 0; }
NATIVE(CreateCloud) { Object* o = createObj(c, ObjType::Cloud); if (o) c.e.cloudInitPuffs(o); return o ? o->handle : 0; }
NATIVE(CreateDefocus) { Object* o = createObj(c, ObjType::Defocus); return o ? o->handle : 0; }
NATIVE(CreateHermite) { Object* o = createObj(c, ObjType::Hermite); return o ? o->handle : 0; }
NATIVE(Destroy) { if (Object* o = c.objOrNull(1)) c.e.destroy(o); return 0; }
NATIVE(TimerDie) { if (Object* o = c.obj(1)) o->suicideFrames = std::max(1, (int)c.i(2) * 60 / 1000); return 0; }
NATIVE(Show) { if (Object* o = c.obj(1)) o->visible = true; return 0; }
NATIVE(Hide) { if (Object* o = c.obj(1)) o->visible = false; return 0; }
NATIVE(ShowChildren) { if (Object* o = c.obj(1)) o->childrenVisible = true; return 0; }
NATIVE(HideChildren) { if (Object* o = c.obj(1)) o->childrenVisible = false; return 0; }

NATIVE(SetPos) {
    Object* o = c.obj(1); if (!o) return 0;
    setPosIn(o, vec4(c.f(2), c.f(3), c.f(4), 1), c.objOrNull(5));
    cancelAnim(o, K("ANMP"));
    return 0;
}
NATIVE(GetPos) {
    Object* o = c.obj(1); if (!o) return 0;
    vec4 v = posIn(o, c.objOrNull(5));
    c.setF(2, v.x); c.setF(3, v.y); c.setF(4, v.z);
    return 0;
}
NATIVE(GetOffPos) {
    // bn: GetOffPos(obj, &x, &y, &z, ox, oy, oz, ref) = Object::GetPos(ref, offset): obj-local offset expressed in ref space
    Object* o = c.obj(1); if (!o) return 0;
    Object* ref = c.objOrNull(8);
    bool refIs2D = ref && ref->win && rootOf(ref) == ref->win->scene2d;
    vec4 w = worldPoint(o, vec4(c.f(5), c.f(6), c.f(7), 1), ref && !refIs2D);
    if (ref) w = ref->worldMatrix().inverse().apply(w);
    c.setF(2, w.x); c.setF(3, w.y); c.setF(4, w.z);
    return 0;
}
NATIVE(SetRot) {
    Object* o = c.obj(1); if (!o) return 0;
    o->quat = quatFromEuler(c.f(2), c.f(3), c.f(4));
    o->mirrorX = false;
    cancelAnim(o, K("ANMR"));
    return 0;
}
NATIVE(GetRot) {
    Object* o = c.obj(1); if (!o) return 0;
    float x, y, z; quatToEuler(o->quat, x, y, z);
    c.setF(2, x); c.setF(3, y); c.setF(4, z);
    return 0;
}
NATIVE(SetQuat) {
    Object* o = c.obj(1); if (!o) return 0;
    o->quat = quatNormalize(vec4(c.f(2), c.f(3), c.f(4), c.f(5)));
    o->mirrorX = false;
    cancelAnim(o, K("ANMR"));
    return 0;
}
NATIVE(GetQuat) {
    Object* o = c.obj(1); if (!o) return 0;
    vec4 q = o->quat;
    c.setF(2, q.x); c.setF(3, q.y); c.setF(4, q.z); c.setF(5, q.w);
    return 0;
}
NATIVE(SetScale) {
    Object* o = c.obj(1); if (!o) return 0;
    o->scale = vec4(c.f(2), c.f(3), c.f(4), 1);
    cancelAnim(o, K("ANMS"));
    return 0;
}
NATIVE(GetScale) { Object* o = c.obj(1); if (!o) return 0; c.setF(2, o->scale.x); c.setF(3, o->scale.y); c.setF(4, o->scale.z); return 0; }
NATIVE(SetLocalScale) { Object* o = c.obj(1); if (!o) return 0; o->localScale = vec4(c.f(2), c.f(3), c.f(4), 1); return 0; }
NATIVE(GetLocalScale) { Object* o = c.obj(1); if (!o) return 0; c.setF(2, o->localScale.x); c.setF(3, o->localScale.y); c.setF(4, o->localScale.z); return 0; }
NATIVE(SetColor) {
    Object* o = c.obj(1); if (!o) return 0;
    o->color = vec4(c.f(2), c.f(3), c.f(4), c.f(5));
    cancelAnim(o, K("ANMC"));
    return 0;
}
NATIVE(GetColor) { Object* o = c.obj(1); if (!o) return 0; c.setF(2, o->color.x); c.setF(3, o->color.y); c.setF(4, o->color.z); c.setF(5, o->color.w); return 0; }
NATIVE(LookAt) {
    // LookAt(obj, target, x, y, z, ref, upx, upy, upz)
    Object* o = c.obj(1); if (!o) return 0;
    vec4 tgt(c.f(3), c.f(4), c.f(5), 1);
    if (Object* t = c.objOrNull(2)) tgt = t->worldMatrix().apply(vec4(0, 0, 0, 1));
    else if (Object* ref = c.objOrNull(6)) tgt = ref->worldMatrix().apply(tgt);
    vec4 eye = o->worldMatrix().apply(vec4(0, 0, 0, 1));
    float fx = tgt.x - eye.x, fy = tgt.y - eye.y, fz = tgt.z - eye.z;
    float l = sqrtf(fx * fx + fy * fy + fz * fz); if (l < 1e-6f) return 0;
    fx /= l; fy /= l; fz /= l;
    float ux = c.argc() >= 9 ? c.f(7) : 0, uy = c.argc() >= 9 ? c.f(8) : 1, uz = c.argc() >= 9 ? c.f(9) : 0;
    if (ux == 0 && uy == 0 && uz == 0) uy = 1;
    // right = up x forward ; up' = forward x right (object looks down +z)
    float rx = uy * fz - uz * fy, ry = uz * fx - ux * fz, rz = ux * fy - uy * fx;
    float rl = sqrtf(rx * rx + ry * ry + rz * rz); if (rl < 1e-6f) return 0;
    rx /= rl; ry /= rl; rz /= rl;
    float vx = fy * rz - fz * ry, vy = fz * rx - fx * rz, vz = fx * ry - fy * rx;
    // rotation matrix columns (right, up, forward) -> quaternion
    float m00 = rx, m01 = vx, m02 = fx, m10 = ry, m11 = vy, m12 = fy, m20 = rz, m21 = vz, m22 = fz;
    float tr = m00 + m11 + m22; vec4 q;
    if (tr > 0) { float s = sqrtf(tr + 1) * 2; q = vec4((m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, s / 4); }
    else if (m00 > m11 && m00 > m22) { float s = sqrtf(1 + m00 - m11 - m22) * 2; q = vec4(s / 4, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s); }
    else if (m11 > m22) { float s = sqrtf(1 + m11 - m00 - m22) * 2; q = vec4((m01 + m10) / s, s / 4, (m12 + m21) / s, (m02 - m20) / s); }
    else { float s = sqrtf(1 + m22 - m00 - m11) * 2; q = vec4((m02 + m20) / s, (m12 + m21) / s, s / 4, (m10 - m01) / s); }
    if (o->parent && o->parent->type != ObjType::Scene) {
        // convert world orientation into parent space (approximation: ignore parent scale)
        vec4 pq{0, 0, 0, 1};
        for (Object* p = o->parent; p && p->type != ObjType::Scene; p = p->parent) pq = quatMul(p->quat, pq);
        pq.x = -pq.x; pq.y = -pq.y; pq.z = -pq.z;
        q = quatMul(pq, q);
    }
    o->quat = quatNormalize(q);
    // A camera aimed this way sees the world mirrored, as bn's does (the Collection's covers read
    // correctly only so). Another object keeps a proper orientation: top.xml aims its ring logo at the
    // scene with the camera aimed back at it, and the logo reads correctly in PSBBN.
    o->mirrorX = o->type == ObjType::Camera;
    cancelAnim(o, K("ANMR"));
    return 0;
}

NATIVE(QuatMultiply) {
    // bn amx_QuatMultiply: QuatMultiply(&x,&y,&z,&w, ax,ay,az,aw, bx,by,bz,bw) -> normalize(a*b)
    vec4 a(c.f(5), c.f(6), c.f(7), c.f(8)), b(c.f(9), c.f(10), c.f(11), c.f(12));
    vec4 r = quatNormalize(quatMul(a, b));
    c.setF(1, r.x); c.setF(2, r.y); c.setF(3, r.z); c.setF(4, r.w);
    return 0;
}
NATIVE(QuatInterp) {
    // bn amx_QuatInterp: QuatInterp(&x,&y,&z,&w, a(4), b(4), t) -> normalize(slerp(a,b,t))
    vec4 a(c.f(5), c.f(6), c.f(7), c.f(8)), b(c.f(9), c.f(10), c.f(11), c.f(12));
    vec4 r = quatNormalize(quatSlerp(a, b, c.f(13)));
    c.setF(1, r.x); c.setF(2, r.y); c.setF(3, r.z); c.setF(4, r.w);
    return 0;
}

// ---- options ----
static cell setOptGeneric(Ctx& c, bool byRefTail) {
    Object* o = c.obj(1); if (!o) return 0;
    uint32_t key = (uint32_t)c.i(2);
    std::vector<cell> v;
    for (int n = 3; n <= c.argc(); n++) {
        if (n == 3 || !byRefTail) v.push_back(c.i(n));
        else { cell* r = c.ref(n); v.push_back(r ? *r : 0); }
    }
    o->opts[key] = v;
    if (c.e.traceNatives) LOGI("  opt #%d %s = %d values", o->handle, keyName(key).c_str(), (int)v.size());
    if (o->type == ObjType::Camera && key == K("BACK") && !v.empty()) {
        uint32_t col = (uint32_t)v[0];
        o->bgColor = vec4((col & 255) / 255.f, (col >> 8 & 255) / 255.f, (col >> 16 & 255) / 255.f, 1);
    }
    return 0;
}
NATIVE(SetOptionI) { return setOptGeneric(c, true); }
NATIVE(SetOptionF) { return setOptGeneric(c, true); }
NATIVE(SetOptionP) {
    // SetOptionP(obj, key, array, count): pointer payload copied by count
    Object* o = c.obj(1); if (!o) return 0;
    uint32_t key = (uint32_t)c.i(2);
    std::vector<cell> v;
    int n = c.argc() >= 4 ? c.i(4) : 4;
    for (int k = 0; k < n && k < 256; k++) { cell* r = c.amx.addr(c.i(3) + 4 * k); v.push_back(r ? *r : 0); }
    o->opts[key] = v;
    return 0;
}
NATIVE(SetOptionS) {
    Object* o = c.obj(1); if (!o) return 0;
    uint32_t key = (uint32_t)c.i(2);
    o->sopts[key] = c.str(3);
    if (key == K("UTF8") || key == K("TEXT")) o->text = c.str(3);
    return 0;
}
static cell getOptGeneric(Ctx& c) {
    Object* o = c.obj(1); if (!o) return 0;
    auto it = o->opts.find((uint32_t)c.i(2));
    if (it == o->opts.end()) return 0;
    for (int n = 3; n <= c.argc(); n++) if ((size_t)(n - 3) < it->second.size()) c.setI(n, it->second[n - 3]);
    return 1;
}
NATIVE(GetOptionI) { return getOptGeneric(c); }
NATIVE(GetOptionF) { return getOptGeneric(c); }
NATIVE(GetOptionP) {
    Object* o = c.obj(1); if (!o) return 0;
    if ((uint32_t)c.i(2) == K("RECT") && (o->type == ObjType::Label || o->type == ObjType::LabelShadow || o->type == ObjType::Textbox)) {
        // bn Label::GetOption RECT: {ready, x, y, w, h} of the rendered text, offset by the alignment
        if (c.i(4) < 5) return 0;
        float w = 0, h = 0;
        if (!o->text.empty()) c.e.labelTexture(o, w, h);
        bool ready = true;   // text is rendered synchronously here (bn: decode finished, even for "")
        int iw = (int)lroundf(w), ih = (int)lroundf(h), x = 0, y = 0;
        int ha = o->optI(K("HALN"), 0, 0), va = o->optI(K("VALN"), 0, 0);
        if (ha == 1) x = -iw / 2; else if (ha == 2) x = -iw;
        if (va == 1) y = ih / 2; else if (va == 4) y = 0; else if (va == 5) y = ih;
        // PLTM reports in FreeType 26.6 fixed point: scripts scale RECT by 1/64
        cell out[5] = {ready ? 1 : 0, x * 64, y * 64, iw * 64, ih * 64};
        for (int k = 0; k < 5; k++) if (cell* r = c.amx.addr(c.i(3) + 4 * k)) *r = out[k];
        return 1;
    }
    auto it = o->opts.find((uint32_t)c.i(2));
    if (it == o->opts.end()) return 0;
    for (size_t k = 0; k < it->second.size() && (int)k < c.i(4); k++) if (cell* r = c.amx.addr(c.i(3) + 4 * (cell)k)) *r = it->second[k];
    return 1;
}
NATIVE(SetItemOptionI) {
    Object* o = c.obj(1); if (!o) return 0;
    std::vector<cell> v;
    for (int n = 4; n <= c.argc(); n++) { if (n == 4) v.push_back(c.i(n)); else { cell* r = c.ref(n); v.push_back(r ? *r : 0); } }
    o->itemOpts[{c.i(2), (uint32_t)c.i(3)}] = v;
    if (c.e.traceNatives) { std::string t; for (cell x : v) { char b[32]; snprintf(b, sizeof b, " %g", cellToF(x)); t += b; } LOGI("  item #%d[%d] %s:%s", o->handle, c.i(2), keyName((uint32_t)c.i(3)).c_str(), t.c_str()); }
    return 0;
}
NATIVE(SetItemOptionP) {
    Object* o = c.obj(1); if (!o) return 0;
    std::vector<cell> v;
    for (int k = 0; k < c.i(5) && k < 256; k++) { cell* r = c.amx.addr(c.i(4) + 4 * k); v.push_back(r ? *r : 0); }
    o->itemOpts[{c.i(2), (uint32_t)c.i(3)}] = v;
    if (c.e.traceNatives) { std::string t; for (cell x : v) { char b[32]; snprintf(b, sizeof b, " %g", cellToF(x)); t += b; } LOGI("  item #%d[%d] %s:%s", o->handle, c.i(2), keyName((uint32_t)c.i(3)).c_str(), t.c_str()); }
    return 0;
}
NATIVE(SetTexture) {
    // SetTexture(obj, texid ^ TEX_XOR, slot/flags, [arg])
    Object* o = c.obj(1); if (!o) return 0;
    cell t = c.i(2);
    int id = t ? (int)((uint32_t)t ^ TEX_XOR) : 0;
    int slot = 0;
    o->tex[slot] = id;
    o->texArg[slot] = c.i(3);
    if (c.e.traceNatives) LOGI("  tex #%d <- %d (%s)", o->handle, id, c.e.texture(id) ? c.e.texture(id)->source.c_str() : "none");
    return 0;
}
NATIVE(SetModel) { return 0; }
NATIVE(InitNodeArray) {   // InitNodeArray(hermite, count [, flags])
    Object* o = c.e.get(c.i(1));
    if (!o) return 0;
    o->nodes.assign(std::max(0, (int)c.i(2)), vec4{0, 0, 0, 1});
    return 1;
}
NATIVE(SetNodePos) {      // SetNodePos(hermite, x, y, z, index)
    Object* o = c.e.get(c.i(1));
    int k = c.i(5);
    if (!o || k < 0) return 0;
    if (k >= (int)o->nodes.size()) o->nodes.resize(k + 1, vec4{0, 0, 0, 1});
    o->nodes[k] = vec4{c.f(2), c.f(3), c.f(4), 1};
    return 1;
}
NATIVE(GetPosHermite) {   // GetPosHermite(hermite, &x, &y, &z, t (0..1 over the path), nodeCount)
    Object* o = c.e.get(c.i(1));
    if (!o || o->nodes.size() < 2) return -1;
    int n = std::min((int)o->nodes.size(), std::max(2, (int)c.i(6)));
    float ft = c.f(5) * (n - 1);
    int seg = (int)std::floor(ft);
    float u = ft - seg;
    if (seg >= n - 1) { seg = n - 2; u = 1; }
    if (seg < 0) { seg = 0; u = 0; }
    auto P = [&](int k) { return o->nodes[std::max(0, std::min(n - 1, k))]; };
    vec4 p0 = P(seg), p1 = P(seg + 1);
    // Catmull-Rom tangents (bn's Hermite::SetSegment derives them from the neighbouring nodes)
    vec4 m0 = (P(seg + 1) - P(seg - 1)) * 0.5f, m1 = (P(seg + 2) - P(seg)) * 0.5f;
    float u2 = u * u, u3 = u2 * u;
    float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
    vec4 r = p0 * h00 + m0 * h10 + p1 * h01 + m1 * h11;
    c.setF(2, r.x); c.setF(3, r.y); c.setF(4, r.z);
    return 1;
}
NATIVE(CreateReference) { return 0; }

// ================= animation =================
NATIVE(AnimMoveLine) {
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = addAnim(o, K("ANMP"), c.f(5), c.f(6), c.i(7));
    a->from = o->pos; a->to = vec4(c.f(2), c.f(3), c.f(4), 1);
    return 0;
}
NATIVE(AnimMoveHermite) {
    // bn amx_AnimMoveHermite(obj, x, y, z, dur, delay, func, k): a Hermite curve from where the object is
    // to (x, y, z). It leaves along the object's current motion (position minus last frame's, times k)
    // only when a move is already running; otherwise from rest. It always arrives at rest.
    Object* o = c.obj(1); if (!o) return 0;
    vec4 from = o->pos, to(c.f(2), c.f(3), c.f(4), 1);
    vec4 lead(0, 0, 0, 0);
    if (findAnim(o, K("ANMP"))) { lead = (o->pos - o->prePos) * c.f(8); lead.w = 0; }
    Animation* a = addAnim(o, K("ANMP"), c.f(5), c.f(6), c.i(7));
    a->hermite = true; a->from = from; a->to = to;
    a->p0 = lead; a->p1 = vec4(0, 0, 0, 0);
    return 0;
}
NATIVE(AnimRotate) {
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = addAnim(o, K("ANMR"), c.f(5), c.f(6), c.i(7));
    float x, y, z; quatToEuler(o->quat, x, y, z);
    a->euler = true; a->from = vec4(x, y, z); a->to = vec4(c.f(2), c.f(3), c.f(4));
    return 0;
}
NATIVE(AnimQuat) {
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = addAnim(o, K("ANMR"), c.f(6), c.f(7), c.i(8));
    a->from = o->quat; a->to = quatNormalize(vec4(c.f(2), c.f(3), c.f(4), c.f(5)));
    return 0;
}
NATIVE(AnimScale) {
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = addAnim(o, K("ANMS"), c.f(5), c.f(6), c.i(7));
    a->from = o->scale; a->to = vec4(c.f(2), c.f(3), c.f(4), 1);
    return 0;
}
NATIVE(AnimColor) {
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = addAnim(o, K("ANMC"), c.f(6), c.f(7), c.i(8));
    a->from = o->color; a->to = vec4(c.f(2), c.f(3), c.f(4), c.f(5));
    return 0;
}
NATIVE(AnimTimerManager) {
    Object* o = c.obj(1); if (!o) return 0;
    addAnim(o, K("ANMT"), c.f(2), c.f(3), c.i(4));
    return 0;
}
static uint32_t animKind(int n) { static const uint32_t k[] = {K("ANMP"), K("ANMR"), K("ANMS"), K("ANMC"), K("ANMT")}; return n >= 0 && n < 5 ? k[n] : 0; }
NATIVE(AnimGetState) {
    // bn: 1 while the delay runs, 2 while animating, 0 when finished or absent
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = findAnim(o, animKind(c.i(2)));
    if (!a || a->state) return 0;
    return a->t < a->delay ? 1 : 2;
}
NATIVE(AnimGetCurrTime) {
    // bn returns Animation::GetCurrValue: the eased value, 0..1 (scripts mix positions with it)
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = findAnim(o, animKind(c.i(2)));
    return a ? fToCell(a->value) : 0;
}
NATIVE(AnimDoTimer) {
    // bn Animation::DoTimer: advances that animation by one frame times the given rate
    Object* o = c.obj(1); if (!o) return 0;
    Animation* a = findAnim(o, animKind(c.i(2)));
    if (!a) return fToCell(1);
    float boost = o->win && o->win->mode == 0 ? c.e.timerBoost : 1.0f;
    Animation::finishEps = boost > 1.01f ? 0.04f : 0.0f;
    return fToCell(a->step(Animation::kFrame * c.f(3) * boost));
}
// bn AnimMod*: retarget the running animation, or set the value directly when none is running.
NATIVE(AnimModMove) { Object* o = c.obj(1); if (!o) return 0; vec4 v(c.f(2), c.f(3), c.f(4), 1); if (Animation* a = findAnim(o, K("ANMP"))) a->to = v; else setPosIn(o, v, nullptr); return 0; }
NATIVE(AnimModRotate) { Object* o = c.obj(1); if (!o) return 0; if (Animation* a = findAnim(o, K("ANMR"))) a->to = vec4(c.f(2), c.f(3), c.f(4)); else { o->quat = quatFromEuler(c.f(2), c.f(3), c.f(4)); o->mirrorX = false; } return 0; }
NATIVE(AnimModQuat) { Object* o = c.obj(1); if (!o) return 0; vec4 q(c.f(2), c.f(3), c.f(4), c.f(5)); if (Animation* a = findAnim(o, K("ANMR"))) a->to = q; else { o->quat = quatNormalize(q); o->mirrorX = false; } return 0; }
NATIVE(AnimModScale) { Object* o = c.obj(1); if (!o) return 0; vec4 v(c.f(2), c.f(3), c.f(4), 1); if (Animation* a = findAnim(o, K("ANMS"))) a->to = v; else o->scale = v; return 0; }
NATIVE(AnimModColor) { Object* o = c.obj(1); if (!o) return 0; vec4 v(c.f(2), c.f(3), c.f(4), c.f(5)); if (Animation* a = findAnim(o, K("ANMC"))) a->to = v; else o->color = v; return 0; }

// ================= scripts & messages =================
NATIVE(AttachScript) {
    // AttachScript(obj, entryPublic, scriptId, args)
    Object* o = c.obj(1); if (!o) return 0;
    std::string entry = c.str(2), id = c.str(3), args = c.str(4);
    if (id.empty()) id = c.s.id; // same script file, different entry point
    if (auto it = o->hook.find(K("SMAL")); it != o->hook.end() && it->second) ((Script*)it->second)->state = 3;
    auto s = std::make_unique<Script>(o->win, o, id, entry, args);
    if (!s->ok()) return 0;
    if (c.e.traceNatives) LOGI("  attach %s/%s to #%d args='%s'", id.c_str(), entry.c_str(), o->handle, args.c_str());
    o->hook[K("SMAL")] = (intptr_t)s.get();
    o->win->scriptList.push_back(std::move(s));
    return 1;
}
NATIVE(ScriptState) {
    Object* o = c.obj(1); if (!o) return 2;
    auto it = o->hook.find(K("SMAL"));
    return it == o->hook.end() || !it->second ? 2 : ((Script*)it->second)->state;
}
NATIVE(GetArg) {
    // GetArg(key, buf, size)
    std::string v = c.s.arg(c.str(1));
    c.setStr(2, v, c.i(3));
    return (cell)v.size();
}
NATIVE(SendMessage) {
    Object* o = c.objOrNull(1);
    if (!o) return 0;
    auto it = o->hook.find(K("SMAL"));
    if (it == o->hook.end() || !it->second) return 0;
    Script* s = (Script*)it->second;
    if (s->state >= 2) return 0;
    Message m; m.a = c.i(2); m.b = c.i(3); m.c = c.i(4); m.d = c.i(5); m.e = c.i(6);
    if (c.e.platform.onScriptMessage && c.e.platform.onScriptMessage(c.s.win ? c.s.win->name : "", c.s.id, m)) return 0;
    s->post(m);
    return 0;
}
NATIVE(SendMessageStr) {
    Object* o = c.objOrNull(1);
    if (!o) return 0;
    auto it = o->hook.find(K("SMAL"));
    if (it == o->hook.end() || !it->second) return 0;
    Script* s = (Script*)it->second;
    Message m; m.a = c.i(2); m.str = c.str(3); m.isStr = true;
    s->post(m);
    return 0;
}
NATIVE(RecvMessage) {
    // RecvMessage(&a,&b,&c,&d,&e) -> 1 if a message was dequeued
    auto& q = c.s.queue;
    for (auto it = q.begin(); it != q.end(); ++it) {
        if (it->isStr) continue;
        c.setI(1, it->a); c.setI(2, it->b); c.setI(3, it->c); c.setI(4, it->d); c.setI(5, it->e);
        q.erase(it);
        return 1;
    }
    return 0;
}
NATIVE(PeekMessage) {
    for (auto& m : c.s.queue) if (!m.isStr) { c.setI(1, m.a); c.setI(2, m.b); c.setI(3, m.c); c.setI(4, m.d); c.setI(5, m.e); return 1; }
    return 0;
}
NATIVE(FindMessage) {
    // FindMessage(msg, &b,&c,&d,&e): remove the first message with id `msg`
    auto& q = c.s.queue;
    for (auto it = q.begin(); it != q.end(); ++it) if (!it->isStr && it->a == c.i(1)) {
        c.setI(2, it->b); c.setI(3, it->c); c.setI(4, it->d); c.setI(5, it->e);
        q.erase(it); return 1;
    }
    return 0;
}
NATIVE(RecvMessageStr) {
    // RecvMessageStr(&msg, buf, size)
    auto& q = c.s.queue;
    for (auto it = q.begin(); it != q.end(); ++it) if (it->isStr) {
        c.setI(1, it->a); c.setStr(2, it->str, c.i(3));
        q.erase(it); return 1;
    }
    return 0;
}
NATIVE(FindMessageStr) {
    auto& q = c.s.queue;
    for (auto it = q.begin(); it != q.end(); ++it) if (it->isStr && it->a == c.i(1)) {
        c.setStr(2, it->str, c.i(3)); q.erase(it); return 1;
    }
    return 0;
}
NATIVE(GetPubVar) {
    // GetPubVar(obj, name) -> value of a public variable of the object's script
    Object* o = c.obj(1); if (!o) return 0;
    auto it = o->hook.find(K("SMAL"));
    if (it == o->hook.end() || !it->second) return 0;
    return ((Script*)it->second)->amx.pubVar(c.str(2));
}
NATIVE(SetPubVar) {
    Object* o = c.obj(1); if (!o) return 0;
    auto it = o->hook.find(K("SMAL"));
    if (it == o->hook.end() || !it->second) return 0;
    ((Script*)it->second)->amx.setPubVar(c.str(2), c.i(3));
    return 0;
}

// ================= system =================
// Menus count their waits in frames (ms * FrameRate / 1000): while the frontend speeds the main window up
// (inertia on the covers), its scripts are told of a slower rate so those waits shorten to match.
NATIVE(FrameRate) {
    bool main = c.self() && c.self()->win && c.self()->win->mode == 0;
    return main && c.e.timerBoost > 1.01f ? (cell)std::lround(60 / c.e.timerBoost) : 60;
}
NATIVE(tickcount) { return (cell)(c.e.time * 1000); }
NATIVE(time) { return (cell)::time(nullptr); }
NATIVE(random) { int r = c.e.bnRand(); return c.i(1) > 0 ? r % c.i(1) : r; }
NATIVE(PadState) {
    // bn: PadState(&held, &repeat, &released, &pressed [, port]) = myPad +0xdc, +0xe0, +0xe2, +0xde
    c.setI(1, (cell)c.e.padHeld);
    c.setI(2, (cell)c.e.padRepeat);
    c.setI(3, (cell)c.e.padReleased);
    c.setI(4, (cell)c.e.padPressed);
    return 0;
}
// bn GetSystemParam (FUN_0051db0c) / SetSystemParam (FUN_0051d8cc). Defaults from SystemParam::Init.
NATIVE(GetSystemParam) {
    int id = c.i(1);
    switch (id) {
    case 0: return 640;                       // screen width
    case 1: return 448;                       // screen height (NTSC frame)
    // 0x2d0 (SystemOptions::s_padEnter) is left at 0: with the Western pad swap done in PadState,
    // fg.amx must keep its default slot order to show "○ Back  × Enter" as on real hardware.
    }
    auto it = c.e.systemParams.find(id);
    if (it != c.e.systemParams.end()) return it->second;
    switch (id) {
    case 0x1f7: return 0xff;  // fg_color_a
    case 0x1f8: return 100;   // fgbar_color_a
    case 0x25a: case 600: case 0x259: return 1; // enable_navimenu / se / bgm
    case 0x191: return 1;     // auth_ok
    }
    return 0;
}
NATIVE(SetSystemParam) {
    int id = c.i(1), v = c.i(2);
    c.e.systemParams[id] = v;
    if (id == 0x1f7) for (auto& w : c.e.windows) if (w->mode == 2) w->alpha = v / 255.0f; // fg window alpha
    return 0;
}
NATIVE(GetSystemParamStr) { auto it = c.e.systemParamStr.find(c.i(1)); c.setStr(2, it == c.e.systemParamStr.end() ? "" : it->second, c.i(3)); return 0; }
NATIVE(SetSystemParamStr) { c.e.systemParamStr[c.i(1)] = c.str(2); return 0; }
NATIVE(System) {
    std::string cmd = c.str(1);
    LOGI("System(\"%s\")", cmd.c_str());
    if (c.e.platform.systemCommand) {
        std::vector<std::string> parts; size_t i = 0;
        while (i <= cmd.size()) { size_t e = cmd.find(' ', i); if (e == std::string::npos) e = cmd.size(); if (e > i) parts.push_back(cmd.substr(i, e - i)); i = e + 1; }
        if (!parts.empty()) { std::string head = parts[0]; parts.erase(parts.begin()); c.e.platform.systemCommand(head, parts); }
    }
    return 0;
}
NATIVE(SystemCommand) {
    // SystemCommand(cmd, args...) — game boot hooks (BootHddApp, BootPs1Cd, ...)
    std::vector<std::string> a;
    std::string cmd = c.str(1);
    for (int n = 2; n <= c.argc(); n++) a.push_back(c.str(n));
    LOGI("SystemCommand(%s, %zu args)", cmd.c_str(), a.size());
    if (c.e.platform.systemCommand) c.e.platform.systemCommand(cmd, a);
    return 0;
}
NATIVE(Abort) { c.amx.raise(AMX_ERR_EXIT); return 0; }
NATIVE(printf) { std::string s = format(c, c.str(1), 2); if (c.e.traceNatives) LOGI("[%s] %s", c.amx.name.c_str(), s.c_str()); return 0; }
NATIVE(sprintf) { c.setStr(1, format(c, c.str(2), 3), 1024); return 0; } // sprintf(dest, fmt, ...)
NATIVE(snprintf) { c.setStr(1, format(c, c.str(3), 4), c.i(2)); return 0; }
NATIVE(strlen) { return (cell)c.str(1).size(); }
NATIVE(strcmp) { return strcmp(c.str(1).c_str(), c.str(2).c_str()); }
NATIVE(strncmp) { return strncmp(c.str(1).c_str(), c.str(2).c_str(), c.i(3)); }
NATIVE(toupper) { return ::toupper(c.i(1)); }
NATIVE(atoi) { return atoi(c.str(1).c_str()); }
NATIVE(atof) { return fToCell((float)atof(c.str(1).c_str())); }
NATIVE(getstring) { c.setStr(1, c.str(2), c.i(3)); return 0; }
NATIVE(swapchars) { uint32_t v = (uint32_t)c.i(1); return (cell)__builtin_bswap32(v); }
NATIVE(min) { return std::min(c.i(1), c.i(2)); }
NATIVE(clamp) { return std::max(c.i(2), std::min(c.i(3), c.i(1))); }
NATIVE(float) { return fToCell((float)c.i(1)); }
NATIVE(floatadd) { return fToCell(c.f(1) + c.f(2)); }
NATIVE(floatsub) { return fToCell(c.f(1) - c.f(2)); }
NATIVE(floatmul) { return fToCell(c.f(1) * c.f(2)); }
NATIVE(floatdiv) { return c.f(2) == 0 ? fToCell(0) : fToCell(c.f(1) / c.f(2)); }
NATIVE(floatcmp) { float a = c.f(1), b = c.f(2); return a < b ? -1 : a > b ? 1 : 0; }
NATIVE(floatround) {
    float v = c.f(1);
    switch (c.i(2)) { case 1: return (cell)floorf(v); case 2: return (cell)ceilf(v); case 3: return (cell)v; default: return (cell)lroundf(v); }
}
NATIVE(sin) { return fToCell(sinf(c.f(1))); }
NATIVE(cos) { return fToCell(cosf(c.f(1))); }
NATIVE(sqrt) { return fToCell(sqrtf(c.f(1))); }
NATIVE(hisClear) { return 0; }
NATIVE(FontID) { return c.i(1); }
NATIVE(GetScreen) {
    Object* o = c.obj(1); if (!o) return 0;
    Object* cam = o->win->camera;
    c.setF(2, cam->vsW); c.setF(3, cam->vsH); c.setF(4, cam->vsD);
    return 0;
}

// ================= windows =================
// bn FUN_00529770: 0 = the caller's own window, 1 = SceneWindow::main_window, 2 = SceneWindow::bg_window
static SceneWindow* windowByIndex(Ctx& c, int n) {
    if (n == 0) return c.s.win;
    int want = n == 1 ? 0 : n == 2 ? 1 : -1; // openWindow modes: 0 main, 1 bg
    for (auto& w : c.e.windows) if (w->mode == want && !w->closing) return w.get();
    return nullptr;
}
NATIVE(wndGetScene) { SceneWindow* w = windowByIndex(c, c.i(1)); return w ? w->scene->handle : 0; }
NATIVE(wndGetName) { SceneWindow* w = windowByIndex(c, c.i(1)); if (!w) return 0; c.setStr(2, w->uri, c.i(3)); return 1; } // (window, buf, size)
NATIVE(wndGetScreen) { c.setI(1, 0); c.setI(2, 0); c.setI(3, c.s.win->screenW); c.setI(4, c.s.win->screenH); return 0; }

// ================= XML / DOM =================
NATIVE(xmlMakeFullPath) { c.setStr(1, c.s.win->fullPath(c.str(1)), c.i(2)); return 0; } // (buf, size): in place
NATIVE(xmlLoadStart) {
    auto& j = c.s.jobs;
    j.xmlUri = c.s.win->fullPath(c.str(1));
    std::vector<uint8_t> d;
    j.xmlDoc.reset();
    if (c.e.vfs.read(j.xmlUri, d)) j.xmlDoc = parseXml(std::string(d.begin(), d.end()));
    j.xmlPending = true;
    j.xmlTarget = c.argc() >= 4 ? c.i(4) : -1;   // 0 = replace main window, 1 = bg window
    j.xmlArgs = c.argc() >= 2 ? c.str(2) : "";
    if (!j.xmlDoc) LOGW("xmlLoadStart: cannot load %s", j.xmlUri.c_str());
    return j.xmlDoc ? 1 : 0;
}
NATIVE(xmlLoadSync) {
    // bn: -1 = no job / failed, 0 = still loading, 1 = done (documents load synchronously here)
    auto& j = c.s.jobs;
    if (!j.xmlPending) return -1;
    j.xmlPending = false;
    if (j.xmlDoc && (j.xmlTarget == 0 || j.xmlTarget == 1)) {
        bool same = false; // bg.xml asks to (re)load itself on every screen: keep the running one
        for (auto& w : c.e.windows) if (w->mode == j.xmlTarget && !w->closing && w->uri == j.xmlUri) same = true;
        if (!same || j.xmlTarget == 0) c.e.pendingNav.push_back({j.xmlUri, j.xmlArgs, j.xmlTarget});
        j.xmlTarget = -1;
    }
    return j.xmlDoc ? 1 : -1;
}
NATIVE(xmlLoadSetOptionI) { return 0; }
NATIVE(xmlLoadAbortAll) { return 0; }
static XmlNode* domNode(Ctx& c, int n) {
    cell h = c.i(n);
    if (h == 0) return c.s.win->resource;
    return c.s.win->node(h);
}
NATIVE(domRoot) { return c.s.win->nodeHandle(c.s.win->resource); }
static XmlNode* findTag(XmlNode* n, const std::string& tag, const std::string& id, bool deep) {
    for (auto& ch : n->children) {
        if (ch->tag.empty()) continue;
        if ((tag.empty() || ch->tag == tag) && (id.empty() || ch->get("id") == id)) return ch.get();
        if (deep) if (XmlNode* r = findTag(ch.get(), tag, id, deep)) return r;
    }
    return nullptr;
}
NATIVE(domFindTag) {
    // domFindTag(node, tag, id, deep)
    XmlNode* n = domNode(c, 1); if (!n) return 0;
    int r = c.s.win->nodeHandle(findTag(n, c.str(2), c.str(3), c.i(4) != 0));
    if (c.e.traceNatives) LOGI("  domFindTag <%s> in <%s id=%s> tag='%s' id='%s' -> %d", "", n->tag.c_str(), n->get("id").c_str(), c.str(2).c_str(), c.str(3).c_str(), r);
    return r;
}
NATIVE(domFirstChild) {
    XmlNode* n = domNode(c, 1); if (!n) return 0;
    std::string tag = c.str(2);
    for (auto& ch : n->children) if (!ch->tag.empty() && (tag.empty() || ch->tag == tag)) return c.s.win->nodeHandle(ch.get());
    return 0;
}
static int siblingStep(Ctx& c, int dir) {
    XmlNode* n = c.s.win->node(c.i(1)); if (!n || !n->parent) return 0;
    std::string tag = c.str(2);
    auto& sib = n->parent->children;
    int idx = -1;
    for (size_t k = 0; k < sib.size(); k++) if (sib[k].get() == n) idx = (int)k;
    for (int k = idx + dir; k >= 0 && k < (int)sib.size(); k += dir)
        if (!sib[k]->tag.empty() && (tag.empty() || sib[k]->tag == tag)) return c.s.win->nodeHandle(sib[k].get());
    return 0;
}
NATIVE(domNext) { return siblingStep(c, 1); }
NATIVE(domPrev) { return siblingStep(c, -1); }
NATIVE(domGetData) {
    // domGetData(node, attr, buf, size): attribute value (or text content when attr is "")
    XmlNode* n = domNode(c, 1); if (!n) return 0;
    std::string a = c.str(2);
    const std::string* v = a.empty() ? nullptr : n->attr(a);
    std::string val = v ? *v : (a.empty() ? n->innerText() : "");
    if (!v && !a.empty()) return 0;
    c.setStr(3, val, c.i(4));
    return (cell)val.size() + 1;
}
NATIVE(domSetData) { XmlNode* n = domNode(c, 1); if (n) n->set(c.str(2), c.str(3)); return 0; }
NATIVE(domAddTag) {
    XmlNode* n = domNode(c, 1); if (!n) return 0;
    auto x = std::make_unique<XmlNode>(); x->tag = c.str(2); x->parent = n;
    XmlNode* raw = x.get(); n->children.push_back(std::move(x));
    return c.s.win->nodeHandle(raw);
}
NATIVE(domInsertTag) { return n_domAddTag(c); }
NATIVE(domRemoveTag) {
    XmlNode* n = c.s.win->node(c.i(1)); if (!n || !n->parent) return 0;
    auto& v = n->parent->children;
    for (auto& h : c.s.win->nodeTable) if (h == n) h = nullptr;
    v.erase(std::remove_if(v.begin(), v.end(), [&](auto& p) { return p.get() == n; }), v.end());
    return 0;
}

// ================= images =================
NATIVE(imgGetResource) { int id = c.e.builtinTexture(c.i(1)); return (cell)((uint32_t)id ^ TEX_XOR); }
NATIVE(imgDecStart) {
    // imgDecStart(path, maxW, maxH, ...)
    auto& j = c.s.jobs;
    int w = 0, h = 0;
    std::string path = c.str(1);
    j.imgTex = c.e.loadTexture(path, c.s.win->dir, &w, &h);
    j.imgPotW = j.imgPotH = 0;
    j.imgW = j.imgOrgW = w; j.imgH = j.imgOrgH = h;
    j.imgOk = j.imgTex != 0;
    j.imgPending = true;
    if (c.e.traceNatives) LOGI("  imgDecStart %s -> tex %d (%dx%d)", path.c_str(), j.imgTex, w, h);
    return j.imgOk ? 1 : 0;
}
NATIVE(imgDecStringStart) {
    // imgDecStringStart(utf8, size, asciiPitch64, kanjiPitch64, maxWidth): render a string into a texture (bn: PLTM font thread).
    // The image sits top-left in a power-of-two texture, as with decoded images (imgTexWidth/Height round up).
    auto& j = c.s.jobs;
    j.imgOk = false; j.imgPending = true; j.imgTex = 0; j.imgPotW = j.imgPotH = 0;
    std::string text = c.str(1);
    // args 3/4 are PLTM's ascii/kanji char pitch in 1/64 px (64 = +1 px per character), not a scale
    float px = (float)c.i(2), pitch = c.i(3) / 64.0f;
    const int over = 2; // oversample for crisp text; reported sizes stay in 640x480 units
    Image img;
    c.e.ensureFonts();
    if (!renderTextImage(c.e.fontPaths, text, px * over, img, over, pitch)) return 0;
    int tw = 1, th = 1;
    // Texture width follows the max-width argument, capped at 256 (the list scripts size planes as
    // min(texW, 256) + 2), so every caption in a list gets the same texture width and they stay aligned.
    int maxW = std::min(c.i(5) > 0 ? c.i(5) : 256, 256) * over;
    while (tw < maxW) tw <<= 1;
    if (img.w > tw) img.w = tw;
    while (th < img.h) th <<= 1;
    Image pot; pot.w = tw; pot.h = th; pot.rgba.assign((size_t)tw * th * 4, 0);
    int srcW = (int)(img.rgba.size() / 4 / std::max(1, img.h));
    for (int y = 0; y < img.h; y++) memcpy(&pot.rgba[(size_t)y * tw * 4], &img.rgba[(size_t)y * srcW * 4], (size_t)img.w * 4);
    j.imgTex = c.e.addTexture(std::move(pot), "string:" + text);
    j.imgW = j.imgOrgW = (img.w + over - 1) / over;
    j.imgH = j.imgOrgH = (img.h + over - 1) / over;
    j.imgPotW = tw / over; j.imgPotH = th / over;
    j.imgOk = true;
    if (c.e.traceNatives) LOGI("  imgDecStringStart '%s' %.0fpx -> tex %d (%dx%d)", text.c_str(), px, j.imgTex, j.imgW, j.imgH);
    return 0;
}
NATIVE(imgDecSync) {
    auto& j = c.s.jobs;
    if (!j.imgPending) return -1;
    j.imgPending = false;
    return j.imgOk ? 1 : -1;
}
NATIVE(imgTrimStart) { return 1; }
NATIVE(imgTrimSync) { return 1; }
NATIVE(imgTexID) { return c.s.jobs.imgTex ? (cell)((uint32_t)c.s.jobs.imgTex ^ TEX_XOR) : 0; }
NATIVE(imgKeepTex) { if (c.i(1)) c.s.jobs.keptTex.push_back((int)((uint32_t)c.i(1) ^ TEX_XOR)); return 0; }
NATIVE(imgReleaseTex) { return 0; }
NATIVE(imgWidth) { return c.s.jobs.imgW; }
NATIVE(imgHeight) { return c.s.jobs.imgH; }
NATIVE(imgOrgWidth) { return c.s.jobs.imgOrgW; }
NATIVE(imgOrgHeight) { return c.s.jobs.imgOrgH; }
NATIVE(imgTexWidth) { if (c.s.jobs.imgPotW) return c.s.jobs.imgPotW; int w = 1; while (w < c.s.jobs.imgW) w <<= 1; return w; }
NATIVE(imgTexHeight) { if (c.s.jobs.imgPotH) return c.s.jobs.imgPotH; int h = 1; while (h < c.s.jobs.imgH) h <<= 1; return h; }
NATIVE(imgTexOrgWidth) { return c.s.jobs.imgOrgW; }
NATIVE(imgTexOrgHeight) { return c.s.jobs.imgOrgH; }

// ================= models (gmo) — not yet supported =================
NATIVE(modelLoadStart) { return 0; }
NATIVE(modelLoadSync) { return -1; }
NATIVE(modelGetInfo) { return 0; }

// ================= lists =================
NATIVE(listSize) { return (cell)c.s.jobs.list.size(); }
NATIVE(listAddLast) { c.s.jobs.list.push_back(c.i(1)); return (cell)c.s.jobs.list.size() - 1; }
NATIVE(listGetAt) { auto& l = c.s.jobs.list; return c.i(1) >= 0 && c.i(1) < (cell)l.size() ? l[c.i(1)] : 0; }
NATIVE(listGetLast) { auto& l = c.s.jobs.list; return l.empty() ? 0 : l.back(); }
NATIVE(listInsert) { auto& l = c.s.jobs.list; int at = std::max(0, std::min((int)l.size(), (int)c.i(1))); l.insert(l.begin() + at, c.i(2)); return 0; }
NATIVE(listRemoveAt) { auto& l = c.s.jobs.list; if (c.i(1) >= 0 && c.i(1) < (cell)l.size()) l.erase(l.begin() + c.i(1)); return 0; }
NATIVE(listRemoveLast) { auto& l = c.s.jobs.list; if (!l.empty()) l.pop_back(); return 0; }
NATIVE(listRemoveAll) { c.s.jobs.list.clear(); return 0; }

// ================= variables (aval) =================
NATIVE(avalSet) { c.e.variables[c.str(1)] = c.str(2); return 0; }
NATIVE(avalDelete) { c.e.variables.erase(c.str(1)); return 0; }
NATIVE(avalGetNum) { auto it = c.e.variables.find(c.str(1)); return it == c.e.variables.end() ? 0 : 1; }
NATIVE(avalGetValue) {
    // avalGetValue(name, index, buf, size)
    // 0 = ok, -1 = no such variable
    auto it = c.e.variables.find(c.str(1));
    if (it == c.e.variables.end()) return -1;
    c.setStr(3, it->second, c.i(4));
    return 0;
}
NATIVE(avalWriteFile) { return 0; }

// ================= sound (stubs routed to platform) =================
NATIVE(soundGetInfo) {
    // soundGetInfo(kind, buf, size): status text; empty = idle (top.amx waits for BGM to stop)
    c.setStr(2, "", c.i(3));
    return 0;
}
NATIVE(soundSePlay) { if (c.e.platform.playSe) c.e.platform.playSe(c.i(1)); return 0; }
NATIVE(sndSePlay) { if (c.e.platform.playSe) c.e.platform.playSe(c.i(1)); return 0; }
NATIVE(sndBgmPlay) { if (c.e.platform.bgm) c.e.platform.bgm(c.i(1), true); return 0; }
NATIVE(sndBgmStop) { if (c.e.platform.bgm) c.e.platform.bgm(0, false); return 0; }
NATIVE(soundBgmStop) { if (c.e.platform.bgm) c.e.platform.bgm(0, false); return 0; }

// ================= top menu module =================
NATIVE(topInit) { return 1; }
NATIVE(topInitStart) { return 1; }
NATIVE(topInitSync) { return 1; }
NATIVE(topIspOpen) { return 0; }
NATIVE(topIspClose) { return 0; }
NATIVE(topIspGetCount) { return 0; }
NATIVE(topIspGetValue) { return 0; }
NATIVE(topIspSync) { return 1; }

// ================= database (sce_game etc.) — filled by the Android library scanner later =================
NATIVE(datOpen) { c.s.jobs.datOpen = true; c.s.jobs.rows.clear(); return 0; }
NATIVE(datClose) { c.s.jobs.datOpen = false; return 0; }
NATIVE(datSQLExec) {
    std::string sql = c.str(1);
    bool ok = c.e.execSql(sql, c.s.jobs.rows);
    LOGI("SQL: %s -> %zu rows", sql.c_str(), c.s.jobs.rows.size());
    return ok ? 0 : -1;
}
NATIVE(datSync) { return 1; }
NATIVE(datGetNum) { return (cell)c.s.jobs.rows.size(); }
NATIVE(datGetData) {
    // bn: datGetData(row, col, buf, size); row 0-based, data columns 1-based (col <= numFields), -1 on range error
    auto& r = c.s.jobs.rows;
    int row = c.i(1), col = c.i(2);
    if (row < 0 || row >= (int)r.size() || col < 0 || col > (int)r[row].size()) return -1;
    std::string v = col == 0 ? std::to_string(row) : r[row][col - 1];
    // game.xml's main script reads the title (column 4) of the game it brings into focus: note which.
    if (col == 4 && r[row].size() == 31 && c.s.id == "main" && c.s.win && c.s.win->name == "game.xml")
        c.e.focusedGameUri = r[row][14];
    if (c.argc() >= 3) c.setStr(3, v, c.argc() >= 4 ? c.i(4) : 256);
    return 0;
}

// ================= network / misc stubs =================
#define STUB(name, val) NATIVE(name) { (void)c; return val; }
STUB(cdlInit, 0) STUB(cdlStart, 0) STUB(cdlExit, 0) STUB(cdlAbort, 0) STUB(cdlSuspend, 0) STUB(cdlGetStatus, 0)
STUB(cdlCheckStart, 0) STUB(cdlCheckSync, 1) STUB(cdlCheckGetError, 0) STUB(cdlQueGetData, 0) STUB(cdlQueRemove, 0)
STUB(authStart, 0) STUB(authGetStatus, 0) STUB(instStart, 0) STUB(instGetStatus, 0)
STUB(downloadStart, 0) STUB(downloadSync, 1) STUB(downloadGetError, 0) STUB(downloadSuspend, 0) STUB(downloadAbort, 0)
STUB(downloadGetData, 0) STUB(downloadSetData, 0) STUB(moviedataReadStart, 0) STUB(moviedataReadSync, 1)
STUB(msgboxStart, 0) STUB(msgboxSync, 1) STUB(skbStart, 0) STUB(skbSync, 1) STUB(skbGetString, 0)
STUB(shortcutGet, 0) STUB(shortcutSet, 0) STUB(shortcutDel, 0) STUB(shortcutNum, 0)
STUB(sverGetDVDVer, 0) STUB(scnfwriteDVDProgBit, 0) STUB(fileLstat, -1) STUB(play, 0)
NATIVE(err10002) { (void)c; return 0; }

// ---- HDD-application boot chain (game.amx): key, init, DES-encode argv, store argv slots, reboot ----
// bn encrypts the boot arguments for the PS2 kernel; here they stay plain and err10023 hands the
// game to the Android emulator instead of rebooting.
NATIVE(err10019) { c.setStr(1, "psbbn-android", 16); return 0; }                 // bnGetKey
NATIVE(err10020) { for (auto& a : c.e.bootArgs) a.clear(); c.e.bootPlain.clear(); return 0; } // bnBootInit
NATIVE(err10021) {                                                               // bnBootDes(src) -> dest, returns length
    std::string v = c.str(1);
    c.e.bootPlain.push_back(v);
    c.setStr(2, v, 0x40);
    return (cell)v.size() + 1;
}
NATIVE(err10022) { int k = c.i(1); if (k >= 0 && k < 8) c.e.bootArgs[k] = c.str(2); return 0; }
NATIVE(err10023) {                                                               // boot with N argv slots
    int n = std::min(8, std::max(0, c.i(1)));
    std::string all;
    for (auto& v : c.e.bootPlain) all += "[" + v + "]";
    LOGI("boot request (%d slots) %s", n, all.c_str());
    const GameEntry* g = nullptr;
    for (auto& v : c.e.bootPlain) if (!g) g = c.e.gameByUri(v);
    if (!g) { LOGW("boot: no library game for %s", all.c_str()); return 0; }
    LOGI("boot: %s (%s) via %s", g->title.c_str(), g->path.c_str(), g->platform == 1 ? "ARMSX1" : "ARMSX2");
    if (c.e.platform.launchGame) c.e.platform.launchGame(*g);
    return 0;
}
NATIVE(err10026) {                                                               // probe HDD app partition
    std::string uri = c.str(1);
    const GameEntry* g = c.e.gameByUri(uri);
    if (c.e.traceNatives) LOGI("  err10026 probe %s -> %s", uri.c_str(), g ? g->path.c_str() : "(none)");
    if (g && c.argc() >= 2) c.setStr(2, g->uri, 128);   // boot target, later passed to bnBootDes
    return g ? 1 : 0;   // 1 = bootable HDD application (game.amx then issues BootHddApp)
}

// ================= registration =================
void Engine::registerNatives(Script& s) {
    Engine* self = this;
    Script* sp = &s;
    auto& names = s.amx.nativeNames();
    for (size_t i = 0; i < names.size(); i++) {
        const std::string name = names[i];
        auto it = table().find(name);
        Fn fn = it != table().end() ? it->second : nullptr;
        if (!fn && name.rfind("err", 0) == 0) fn = n_err10002; // errNNNNN: show-error helpers
        if (!fn) {
            if (unimplementedSeen.insert(name).second) LOGW("native not implemented: %s", name.c_str());
            s.amx.bindNative((int)i, [self, name](Amx&, const cell*) -> cell {
                (void)self; return 0;
            });
            continue;
        }
        s.amx.bindNative((int)i, [self, sp, fn, name](Amx& amx, const cell* p) -> cell {
            Ctx c{*self, *sp, amx, p};
            cell r = fn(c);
            if (self->traceNatives && name != "printf" && name.rfind("float", 0) != 0 && name != "swapchars" && name != "sin" && name != "cos") {
                std::string a;
                for (int k = 1; k <= p[0] / 4 && k <= 9; k++) { char b[24]; snprintf(b, sizeof b, "%s%d", k > 1 ? "," : "", p[k]); a += b; }
                LOGI("  %s %s(%s) = %d", amx.name.c_str(), name.c_str(), a.c_str(), r);
            }
            return r;
        });
    }
}

} // namespace bn
