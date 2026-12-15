#include "util.h"
#include "log.h"
#include <fstream>
#include <iterator>
#include <sys/stat.h>

namespace bn {

bool (*platformDecodeImage)(const std::vector<uint8_t>&, Image&) = nullptr;

// ---------------- VFS ----------------
std::string dirOf(const std::string& p) {
    auto i = p.find_last_of('/');
    return i == std::string::npos ? "" : p.substr(0, i);
}

std::string normalizePath(const std::string& p) {
    std::vector<std::string> parts;
    size_t i = 0;
    bool abs = !p.empty() && p[0] == '/';
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        std::string s = p.substr(i, j - i);
        if (s == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!s.empty() && s != ".") parts.push_back(s);
        i = j + 1;
    }
    std::string r = abs ? "/" : "";
    for (size_t k = 0; k < parts.size(); k++) { if (k) r += "/"; r += parts[k]; }
    return r;
}

std::string Vfs::resolve(const std::string& uriIn, const std::string& baseDir) const {
    std::string uri = uriIn;
    if (!root.empty() && uri.rfind(root + "/", 0) == 0) return normalizePath(uri); // already a host path
    auto q = uri.find('?');
    if (q != std::string::npos) uri = uri.substr(0, q);
    if (uri.rfind("file:", 0) == 0) uri = uri.substr(5);
    if (uri.rfind("//", 0) == 0) uri = uri.substr(1);
    std::string path;
    if (!uri.empty() && uri[0] == '/') path = root + uri;           // "/opt0/bn/..."
    else if (!baseDir.empty()) path = baseDir + "/" + uri;          // relative to current document
    else path = root + "/" + uri;
    return normalizePath(path);
}

std::string Vfs::toUri(const std::string& path) const {
    if (path.rfind(root, 0) == 0) return "file:" + path.substr(root.size());
    return path;
}

bool Vfs::read(const std::string& uri, std::vector<uint8_t>& out, const std::string& baseDir) const {
    std::string p = resolve(uri, baseDir);
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool Vfs::exists(const std::string& uri, const std::string& baseDir) const {
    struct stat st;
    return stat(resolve(uri, baseDir).c_str(), &st) == 0;
}

// ---------------- XML ----------------
namespace {
struct XmlParser {
    const std::string& s; size_t i = 0; std::string err;
    explicit XmlParser(const std::string& src) : s(src) {}
    static std::string decode(const std::string& in) {
        std::string o; o.reserve(in.size());
        for (size_t k = 0; k < in.size(); k++) {
            if (in[k] != '&') { o += in[k]; continue; }
            size_t e = in.find(';', k);
            if (e == std::string::npos) { o += in[k]; continue; }
            std::string ent = in.substr(k + 1, e - k - 1);
            if (ent == "lt") o += '<'; else if (ent == "gt") o += '>'; else if (ent == "amp") o += '&';
            else if (ent == "quot") o += '"'; else if (ent == "apos") o += '\'';
            else if (!ent.empty() && ent[0] == '#') {
                unsigned long cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? strtoul(ent.c_str() + 2, nullptr, 16) : strtoul(ent.c_str() + 1, nullptr, 10);
                if (cp < 0x80) o += (char)cp;
                else if (cp < 0x800) { o += (char)(0xC0 | cp >> 6); o += (char)(0x80 | (cp & 0x3f)); }
                else if (cp < 0x10000) { o += (char)(0xE0 | cp >> 12); o += (char)(0x80 | (cp >> 6 & 0x3f)); o += (char)(0x80 | (cp & 0x3f)); }
                else { o += (char)(0xF0 | cp >> 18); o += (char)(0x80 | (cp >> 12 & 0x3f)); o += (char)(0x80 | (cp >> 6 & 0x3f)); o += (char)(0x80 | (cp & 0x3f)); }
            } else { o += in.substr(k, e - k + 1); }
            k = e;
        }
        return o;
    }
    bool ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    void skipWs() { while (i < s.size() && ws(s[i])) i++; }
    std::string name() { size_t b = i; while (i < s.size() && !ws(s[i]) && s[i] != '>' && s[i] != '/' && s[i] != '=') i++; return s.substr(b, i - b); }
    bool parseChildren(XmlNode* parent) {
        while (i < s.size()) {
            if (s[i] != '<') {
                size_t e = s.find('<', i);
                if (e == std::string::npos) e = s.size();
                std::string t = s.substr(i, e - i);
                bool blank = true; for (char c : t) if (!ws(c)) { blank = false; break; }
                if (!blank) { auto n = std::make_unique<XmlNode>(); n->text = decode(t); n->parent = parent; parent->children.push_back(std::move(n)); }
                i = e; continue;
            }
            if (s.compare(i, 4, "<!--") == 0) { size_t e = s.find("-->", i); i = e == std::string::npos ? s.size() : e + 3; continue; }
            if (s.compare(i, 9, "<![CDATA[") == 0) {
                size_t e = s.find("]]>", i);
                auto n = std::make_unique<XmlNode>(); n->text = s.substr(i + 9, e - i - 9); n->parent = parent; parent->children.push_back(std::move(n));
                i = e == std::string::npos ? s.size() : e + 3; continue;
            }
            if (s.compare(i, 2, "<?") == 0 || s.compare(i, 2, "<!") == 0) { size_t e = s.find('>', i); i = e == std::string::npos ? s.size() : e + 1; continue; }
            if (s.compare(i, 2, "</") == 0) { size_t e = s.find('>', i); i = e == std::string::npos ? s.size() : e + 1; return true; }
            i++;
            auto n = std::make_unique<XmlNode>();
            n->tag = name(); n->parent = parent;
            for (;;) {
                skipWs();
                if (i >= s.size()) { err = "eof in tag"; return false; }
                if (s[i] == '/') { i += 2; parent->children.push_back(std::move(n)); break; }
                if (s[i] == '>') { i++; XmlNode* raw = n.get(); parent->children.push_back(std::move(n)); if (!parseChildren(raw)) return false; break; }
                std::string k = name(); skipWs();
                std::string v;
                if (i < s.size() && s[i] == '=') {
                    i++; skipWs();
                    char q = s[i];
                    if (q == '"' || q == '\'') { size_t e = s.find(q, i + 1); v = decode(s.substr(i + 1, e - i - 1)); i = e + 1; }
                    else v = name();
                }
                n->attrs.emplace_back(k, v);
            }
        }
        return true;
    }
};
} // namespace

std::unique_ptr<XmlNode> parseXml(const std::string& src, std::string* err) {
    XmlParser p(src);
    auto doc = std::make_unique<XmlNode>();
    doc->tag = "#document";
    if (!p.parseChildren(doc.get())) { if (err) *err = p.err; return nullptr; }
    return doc;
}

// ---------------- TIM2 ----------------
namespace {
uint8_t a8(uint32_t a) { return a >= 0x80 ? 255 : (uint8_t)(a * 2); }
void color(const uint8_t* p, int type, uint8_t* o) {
    if (type == 3) { o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = a8(p[3]); }
    else if (type == 2) { o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = 255; }
    else {
        uint16_t v = p[0] | p[1] << 8;
        o[0] = (v & 31) * 255 / 31; o[1] = (v >> 5 & 31) * 255 / 31; o[2] = (v >> 10 & 31) * 255 / 31; o[3] = (v & 0x8000) ? 255 : 0;
    }
}
} // namespace

bool decodeTim2(const std::vector<uint8_t>& d, Image& out, int picture) {
    if (d.size() < 16 || memcmp(d.data(), "TIM2", 4) != 0) return false;
    int count = d[6] | d[7] << 8;
    size_t o = 16;
    if (d[5] & 1) o = 128; // 128-byte aligned format
    for (int k = 0; k < count && o + 48 <= d.size(); k++) {
        uint32_t total, clutSize, imgSize; uint16_t hdr, colors, w, h; uint8_t fmt, mip, cct, ict;
        memcpy(&total, &d[o], 4); memcpy(&clutSize, &d[o + 4], 4); memcpy(&imgSize, &d[o + 8], 4);
        memcpy(&hdr, &d[o + 12], 2); memcpy(&colors, &d[o + 14], 2);
        fmt = d[o + 16]; mip = d[o + 17]; cct = d[o + 18]; ict = d[o + 19];
        memcpy(&w, &d[o + 20], 2); memcpy(&h, &d[o + 22], 2);
        (void)fmt; (void)mip;
        if (k != picture) { o += total; continue; }
        const uint8_t* pix = &d[o + hdr];
        const uint8_t* clut = &d[o + hdr + imgSize];
        if (o + hdr + imgSize + clutSize > d.size()) return false;
        std::vector<uint8_t> pal;
        if (ict == 4 || ict == 5) {
            int ctype = cct & 0x3f, sz = ctype == 3 ? 4 : ctype == 2 ? 3 : 2;
            pal.resize(colors * 4);
            for (int i = 0; i < colors; i++) color(clut + i * sz, ctype, &pal[i * 4]);
            if (ict == 5 && !(cct & 0x80) && colors >= 256) { // CSM1 swizzled palette
                std::vector<uint8_t> p2 = pal;
                for (int i = 0; i < colors; i++) {
                    int j = (i & ~0x18) | ((i & 8) << 1) | ((i & 0x10) >> 1);
                    memcpy(&p2[i * 4], &pal[j * 4], 4);
                }
                pal.swap(p2);
            }
        }
        out.w = w; out.h = h; out.rgba.resize((size_t)w * h * 4);
        for (int i = 0; i < w * h; i++) {
            uint8_t* px = &out.rgba[i * 4];
            switch (ict) {
            case 5: memcpy(px, &pal[pix[i] * 4], 4); break;
            case 4: { int idx = (i & 1) ? pix[i >> 1] >> 4 : pix[i >> 1] & 15; memcpy(px, &pal[idx * 4], 4); break; }
            case 3: color(pix + i * 4, 3, px); break;
            case 2: color(pix + i * 3, 2, px); break;
            case 1: color(pix + i * 2, 1, px); break;
            default: return false;
            }
        }
        return true;
    }
    return false;
}

bool decodeImage(const std::vector<uint8_t>& d, Image& out) {
    if (decodeTim2(d, out)) return true;
    if (platformDecodeImage) return platformDecodeImage(d, out);
    return false;
}

// ---------------- math ----------------
mat4 mat4::fromQuat(const vec4& q) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    mat4 r = identity();
    r.m[0] = 1 - 2 * (y * y + z * z); r.m[1] = 2 * (x * y + z * w); r.m[2] = 2 * (x * z - y * w);
    r.m[4] = 2 * (x * y - z * w); r.m[5] = 1 - 2 * (x * x + z * z); r.m[6] = 2 * (y * z + x * w);
    r.m[8] = 2 * (x * z + y * w); r.m[9] = 2 * (y * z - x * w); r.m[10] = 1 - 2 * (x * x + y * y);
    return r;
}
mat4 mat4::perspective(float fovy, float aspect, float zn, float zf) {
    mat4 r{}; float f = 1.0f / tanf(fovy / 2);
    r.m[0] = f / aspect; r.m[5] = f; r.m[10] = (zf + zn) / (zn - zf); r.m[11] = -1; r.m[14] = 2 * zf * zn / (zn - zf);
    return r;
}
mat4 mat4::ortho(float l, float r_, float b, float t, float zn, float zf) {
    mat4 r = identity();
    r.m[0] = 2 / (r_ - l); r.m[5] = 2 / (t - b); r.m[10] = -2 / (zf - zn);
    r.m[12] = -(r_ + l) / (r_ - l); r.m[13] = -(t + b) / (t - b); r.m[14] = -(zf + zn) / (zf - zn);
    return r;
}
mat4 mat4::inverse() const {
    const float* a = m; mat4 r; float* inv = r.m;
    inv[0] = a[5]*a[10]*a[15]-a[5]*a[11]*a[14]-a[9]*a[6]*a[15]+a[9]*a[7]*a[14]+a[13]*a[6]*a[11]-a[13]*a[7]*a[10];
    inv[4] = -a[4]*a[10]*a[15]+a[4]*a[11]*a[14]+a[8]*a[6]*a[15]-a[8]*a[7]*a[14]-a[12]*a[6]*a[11]+a[12]*a[7]*a[10];
    inv[8] = a[4]*a[9]*a[15]-a[4]*a[11]*a[13]-a[8]*a[5]*a[15]+a[8]*a[7]*a[13]+a[12]*a[5]*a[11]-a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14]+a[4]*a[10]*a[13]+a[8]*a[5]*a[14]-a[8]*a[6]*a[13]-a[12]*a[5]*a[10]+a[12]*a[6]*a[9];
    inv[1] = -a[1]*a[10]*a[15]+a[1]*a[11]*a[14]+a[9]*a[2]*a[15]-a[9]*a[3]*a[14]-a[13]*a[2]*a[11]+a[13]*a[3]*a[10];
    inv[5] = a[0]*a[10]*a[15]-a[0]*a[11]*a[14]-a[8]*a[2]*a[15]+a[8]*a[3]*a[14]+a[12]*a[2]*a[11]-a[12]*a[3]*a[10];
    inv[9] = -a[0]*a[9]*a[15]+a[0]*a[11]*a[13]+a[8]*a[1]*a[15]-a[8]*a[3]*a[13]-a[12]*a[1]*a[11]+a[12]*a[3]*a[9];
    inv[13] = a[0]*a[9]*a[14]-a[0]*a[10]*a[13]-a[8]*a[1]*a[14]+a[8]*a[2]*a[13]+a[12]*a[1]*a[10]-a[12]*a[2]*a[9];
    inv[2] = a[1]*a[6]*a[15]-a[1]*a[7]*a[14]-a[5]*a[2]*a[15]+a[5]*a[3]*a[14]+a[13]*a[2]*a[7]-a[13]*a[3]*a[6];
    inv[6] = -a[0]*a[6]*a[15]+a[0]*a[7]*a[14]+a[4]*a[2]*a[15]-a[4]*a[3]*a[14]-a[12]*a[2]*a[7]+a[12]*a[3]*a[6];
    inv[10] = a[0]*a[5]*a[15]-a[0]*a[7]*a[13]-a[4]*a[1]*a[15]+a[4]*a[3]*a[13]+a[12]*a[1]*a[7]-a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14]+a[0]*a[6]*a[13]+a[4]*a[1]*a[14]-a[4]*a[2]*a[13]-a[12]*a[1]*a[6]+a[12]*a[2]*a[5];
    inv[3] = -a[1]*a[6]*a[11]+a[1]*a[7]*a[10]+a[5]*a[2]*a[11]-a[5]*a[3]*a[10]-a[9]*a[2]*a[7]+a[9]*a[3]*a[6];
    inv[7] = a[0]*a[6]*a[11]-a[0]*a[7]*a[10]-a[4]*a[2]*a[11]+a[4]*a[3]*a[10]+a[8]*a[2]*a[7]-a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11]+a[0]*a[7]*a[9]+a[4]*a[1]*a[11]-a[4]*a[3]*a[9]-a[8]*a[1]*a[7]+a[8]*a[3]*a[5];
    inv[15] = a[0]*a[5]*a[10]-a[0]*a[6]*a[9]-a[4]*a[1]*a[10]+a[4]*a[2]*a[9]+a[8]*a[1]*a[6]-a[8]*a[2]*a[5];
    float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if (det == 0) return identity();
    for (int i = 0; i < 16; i++) inv[i] /= det;
    return r;
}
vec4 quatMul(const vec4& a, const vec4& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
vec4 quatNormalize(const vec4& q) {
    float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 0 ? vec4(q.x / l, q.y / l, q.z / l, q.w / l) : vec4(0, 0, 0, 1);
}
vec4 quatFromEuler(float rx, float ry, float rz) {
    vec4 qx(sinf(rx / 2), 0, 0, cosf(rx / 2)), qy(0, sinf(ry / 2), 0, cosf(ry / 2)), qz(0, 0, sinf(rz / 2), cosf(rz / 2));
    return quatMul(qz, quatMul(qy, qx));
}
void quatToEuler(const vec4& q, float& rx, float& ry, float& rz) {
    rx = atan2f(2 * (q.w * q.x + q.y * q.z), 1 - 2 * (q.x * q.x + q.y * q.y));
    float s = 2 * (q.w * q.y - q.z * q.x);
    ry = fabsf(s) >= 1 ? copysignf((float)M_PI / 2, s) : asinf(s);
    rz = atan2f(2 * (q.w * q.z + q.x * q.y), 1 - 2 * (q.y * q.y + q.z * q.z));
}
vec4 quatSlerp(const vec4& a, const vec4& b0, float t) {
    vec4 b = b0;
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { d = -d; b = b * -1; }
    if (d > 0.9995f) return quatNormalize(a + (b - a) * t);
    float th = acosf(d), s = sinf(th);
    return a * (sinf((1 - t) * th) / s) + b * (sinf(t * th) / s);
}

} // namespace bn
