// Small support pieces: virtual file system, XML DOM, TIM2 decoding, vector math.
#pragma once
#include <cstdint>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <map>

namespace bn {

// ---------- VFS ----------
// PSBBN paths look like "file:/opt0/bn/script/top.xml" or are relative to the current document.
// root/opt0 = __linux.4 (bn), root/opt1 = __linux.7 (databases); see host/import tools.
struct Vfs {
    std::string root;
    std::string resolve(const std::string& uri, const std::string& baseDir = "") const; // -> absolute host path
    std::string toUri(const std::string& path) const;                                   // host path -> "file:/..."
    bool read(const std::string& uri, std::vector<uint8_t>& out, const std::string& baseDir = "") const;
    bool exists(const std::string& uri, const std::string& baseDir = "") const;
};
std::string dirOf(const std::string& path);
std::string normalizePath(const std::string& path);

// ---------- XML ----------
struct XmlNode {
    std::string tag;                         // empty for text nodes
    std::string text;                        // text content for text nodes
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<std::unique_ptr<XmlNode>> children;
    XmlNode* parent = nullptr;
    const std::string* attr(const std::string& k) const {
        for (auto& a : attrs) if (a.first == k) return &a.second;
        return nullptr;
    }
    std::string get(const std::string& k, const std::string& def = "") const { auto* v = attr(k); return v ? *v : def; }
    void set(const std::string& k, const std::string& v) {
        for (auto& a : attrs) if (a.first == k) { a.second = v; return; }
        attrs.emplace_back(k, v);
    }
    XmlNode* firstElement() const { for (auto& c : children) if (!c->tag.empty()) return c.get(); return nullptr; }
    std::string innerText() const { std::string s; for (auto& c : children) if (c->tag.empty()) s += c->text; return s; }
};
std::unique_ptr<XmlNode> parseXml(const std::string& src, std::string* err = nullptr);

// ---------- Images ----------
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; // straight alpha, 0..255
};
bool decodeTim2(const std::vector<uint8_t>& d, Image& out, int picture = 0);
bool decodeImage(const std::vector<uint8_t>& d, Image& out); // TIM2, or PNG/JPEG via platform hook
// Platform decoder for PNG/JPEG (Android: AndroidBitmap/ImageDecoder; host: stb or none).
extern bool (*platformDecodeImage)(const std::vector<uint8_t>& d, Image& out);

// ---------- Math ----------
struct vec4 {
    float x = 0, y = 0, z = 0, w = 0;
    vec4() = default;
    vec4(float a, float b, float c, float d = 0) : x(a), y(b), z(c), w(d) {}
    vec4 operator+(const vec4& o) const { return {x + o.x, y + o.y, z + o.z, w + o.w}; }
    vec4 operator-(const vec4& o) const { return {x - o.x, y - o.y, z - o.z, w - o.w}; }
    vec4 operator*(float s) const { return {x * s, y * s, z * s, w * s}; }
};
struct mat4 {
    float m[16]; // column-major, m[col*4+row]
    static mat4 identity() { mat4 r{}; for (int i = 0; i < 16; i++) r.m[i] = (i % 5 == 0); return r; }
    mat4 operator*(const mat4& b) const {
        mat4 r{};
        for (int c = 0; c < 4; c++) for (int rr = 0; rr < 4; rr++) {
            float s = 0; for (int k = 0; k < 4; k++) s += m[k * 4 + rr] * b.m[c * 4 + k];
            r.m[c * 4 + rr] = s;
        }
        return r;
    }
    vec4 apply(const vec4& v) const {
        return {m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12] * v.w, m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13] * v.w,
                m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14] * v.w, m[3] * v.x + m[7] * v.y + m[11] * v.z + m[15] * v.w};
    }
    static mat4 translate(float x, float y, float z) { mat4 r = identity(); r.m[12] = x; r.m[13] = y; r.m[14] = z; return r; }
    static mat4 scale(float x, float y, float z) { mat4 r = identity(); r.m[0] = x; r.m[5] = y; r.m[10] = z; return r; }
    static mat4 fromQuat(const vec4& q);
    static mat4 perspective(float fovyRad, float aspect, float zn, float zf);
    static mat4 ortho(float l, float r, float b, float t, float zn, float zf);
    mat4 inverse() const;
};
vec4 quatFromEuler(float rx, float ry, float rz); // radians, applied X then Y then Z
vec4 quatMul(const vec4& a, const vec4& b);
vec4 quatSlerp(const vec4& a, const vec4& b, float t);
vec4 quatNormalize(const vec4& q);
void quatToEuler(const vec4& q, float& rx, float& ry, float& rz);

inline float cellToF(int32_t c) { float f; memcpy(&f, &c, 4); return f; }
inline int32_t fToCell(float f) { int32_t c; memcpy(&c, &f, 4); return c; }
inline uint32_t fourcc(const char* s) { return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint32_t)s[3]; }

} // namespace bn
