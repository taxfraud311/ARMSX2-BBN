// Label text rendering: bn's own fonts (decrypted from the imported .PST files), system fonts as fallback.
#include "engine.h"
#include "log.h"
#include <cmath>
#include <cstring>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"

namespace bn {

namespace {
struct FontFace {
    std::vector<uint8_t> data;
    stbtt_fontinfo info{};
    bool ok = false;
    std::string name;
};

// bn's own fonts (decrypted .PST, set by the engine from the imported files) come first; system fonts after,
// for glyphs the PST pair lacks. Each glyph uses the first face that has it.
std::vector<std::vector<uint8_t>> g_bnFonts;
bool g_facesDirty = true;

bool load(FontFace& f, std::vector<uint8_t>&& d, const std::string& name) {
    f.data = std::move(d);
    int off = stbtt_GetFontOffsetForIndex(f.data.data(), 0);
    f.ok = off >= 0 && stbtt_InitFont(&f.info, f.data.data(), off);
    f.name = name;
    return f.ok;
}

std::vector<FontFace>& faces(const std::vector<std::string>& paths) {
    static std::vector<FontFace> fs;
    if (!g_facesDirty) return fs;
    g_facesDirty = false;
    fs.clear();
    fs.reserve(g_bnFonts.size() + paths.size());
    for (size_t i = 0; i < g_bnFonts.size(); i++) {
        FontFace f;
        if (load(f, std::vector<uint8_t>(g_bnFonts[i]), "bn font " + std::to_string(i))) fs.push_back(std::move(f));
    }
    for (const std::string& p : paths) {
        FILE* fp = fopen(p.c_str(), "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END);
        long n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        std::vector<uint8_t> d(n > 0 ? n : 0);
        size_t got = n > 0 ? fread(d.data(), 1, n, fp) : 0;
        fclose(fp);
        if (got != (size_t)n) continue;
        FontFace f;
        if (load(f, std::move(d), p)) fs.push_back(std::move(f));
    }
    for (auto& f : fs) LOGI("text: font %s", f.name.c_str());
    if (fs.empty()) LOGW("text: no usable font; labels will be blank");
    return fs;
}

// minimal UTF-8 decoder
std::vector<int> utf8(const std::string& s) {
    std::vector<int> out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int cp, len;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1f; len = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0f; len = 3; }
        else if ((c >> 3) == 30) { cp = c & 0x07; len = 4; }
        else { i++; continue; }
        if (i + len > s.size()) break;
        for (int k = 1; k < len; k++) cp = (cp << 6) | (s[i + k] & 0x3f);
        out.push_back(cp);
        i += len;
    }
    return out;
}
} // namespace

void setBnFonts(std::vector<std::vector<uint8_t>> fonts) {
    g_bnFonts = std::move(fonts);
    g_facesDirty = true;
}

// Renders `text` with an em size of `px` pixels (as FreeType's FT_Set_Pixel_Sizes, which bn's PLTM font library
// sits on) into a white RGBA image (alpha = coverage). Multi-line on '\n'. `over` is the raster oversampling already
// folded into px: advances are laid out at 1x, rounded to whole pixels as hinted FreeType advances are, plus
// `pitch` extra pixels per character (PLTM's char pitch: Label/TextField default 64/64 = 1 px).
bool renderTextImage(const std::vector<std::string>& fontPaths, const std::string& text, float px, Image& out, int over, float pitch) {
    auto& fs = faces(fontPaths);
    if (fs.empty() || text.empty() || px <= 0) return false;
    FontFace& f0 = fs[0];
    float scale0 = stbtt_ScaleForMappingEmToPixels(&f0.info, px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f0.info, &asc, &desc, &gap);
    float lineH = (asc - desc + gap) * scale0;
    struct G { FontFace* f; int glyph; float scale; };
    auto pick = [&](int cp) -> G {
        for (auto& f : fs)
            if (int g = stbtt_FindGlyphIndex(&f.info, cp)) return {&f, g, stbtt_ScaleForMappingEmToPixels(&f.info, px)};
        return {&f0, 0, scale0};
    };
    std::vector<std::vector<G>> lines(1);
    for (int cp : utf8(text)) {
        if (cp == '\n') lines.emplace_back();
        else lines.back().push_back(pick(cp));
    }
    if (over < 1) over = 1;
    auto advance = [&](const G& a, const G* b) {
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&a.f->info, a.glyph, &adv, &lsb);
        float x = adv * a.scale;
        if (b && b->f == a.f) x += stbtt_GetGlyphKernAdvance(&a.f->info, a.glyph, b->glyph) * a.scale;
        return (roundf(x / over) + pitch) * over;
    };
    int w = 1;
    for (auto& l : lines) {
        float x = 0;
        for (size_t i = 0; i < l.size(); i++) x += advance(l[i], i + 1 < l.size() ? &l[i + 1] : nullptr);
        w = std::max(w, (int)ceilf(x) + 2);
    }
    int h = (int)ceilf(lineH * lines.size()) + 2;
    out.w = w; out.h = h;
    out.rgba.assign((size_t)w * h * 4, 0);
    std::vector<uint8_t> cov((size_t)w * h, 0);
    for (size_t li = 0; li < lines.size(); li++) {
        auto& l = lines[li];
        float x = 1, base = 1 + li * lineH + asc * scale0;
        for (size_t i = 0; i < l.size(); i++) {
            const G& g = l[i];
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBoxSubpixel(&g.f->info, g.glyph, g.scale, g.scale, x - floorf(x), 0, &x0, &y0, &x1, &y1);
            int gx = (int)floorf(x) + x0, gy = (int)roundf(base) + y0, gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0) {
                std::vector<uint8_t> bm((size_t)gw * gh);
                stbtt_MakeGlyphBitmapSubpixel(&g.f->info, bm.data(), gw, gh, gw, g.scale, g.scale, x - floorf(x), 0, g.glyph);
                for (int yy = 0; yy < gh; yy++) for (int xx = 0; xx < gw; xx++) {
                    int X = gx + xx, Y = gy + yy;
                    if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
                    uint8_t& c = cov[(size_t)Y * w + X];
                    c = (uint8_t)std::min(255, c + bm[(size_t)yy * gw + xx]);
                }
            }
            x += advance(g, i + 1 < l.size() ? &l[i + 1] : nullptr);
        }
    }
    for (size_t i = 0; i < cov.size(); i++) {
        uint8_t* p = &out.rgba[i * 4];
        p[0] = p[1] = p[2] = 255; p[3] = cov[i];
    }
    return true;
}

} // namespace bn
