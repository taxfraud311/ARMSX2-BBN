#include "armsx2_frontend.h"
#include "log.h"
#include <algorithm>
#include <cstdio>

namespace bn {

namespace {

// TEXT entries of game.xml relabelled for ARMSX2's screens.
struct Relabel { const char* id; const char* value; };
const Relabel kGameXml[] = {
    {"msggame_chtop_psdisc", "Browser"},                 // the album menu's second row
    {"msggame_btn_option", "System"},      // Triangle's hint (game.xml)
    {"msgtop_btn_option", "System"},       // Triangle's hint (fg.xml's pad-help bar)
    {"msggame_error_nodisc", "Memory cards and discs"}, // the page behind the Browser
};

void relabel(XmlNode& n) {
    if (n.tag == "TEXT") {
        if (const std::string* id = n.attr("id"))
            for (auto& r : kGameXml)
                if (*id == r.id) n.set("value", r.value);
    }
    for (auto& c : n.children) relabel(*c);
}

} // namespace

bool Armsx2Frontend::inCollection(const Engine& e) const {
    // The Game Collection is the main window, with no modal over it (a dialog, PSBBN's own menus).
    const SceneWindow* main = nullptr;
    for (auto& w : e.windows) {
        if (w->closing) continue;
        if (w->mode == 3) return false;
        if (w->mode == 0) main = w.get();
    }
    return main && main->name == "game.xml";
}

void Armsx2Frontend::install(Engine& e) {
    e.platform.patchXml = [](const std::string& window, XmlNode& root) {
        if (window == "game.xml" || window == "fg.xml") relabel(root);
    };
    e.platform.onScriptMessage = [this](const std::string& window, const std::string& script, const Message& m) {
        // Cross on the album menu: radio_button_v tells the scene which row was chosen. Row 1 (the disc
        // page, now "Browser") opens PS2 Mode's Browser; the page itself still opens underneath and is
        // where the player is when the Browser closes (the album menu, on "Browser").
        if (window == "game.xml" && script == "radio_button_v" && (uint32_t)m.a == K("CHNG") && m.b == 1) {
            LOGI("armsx2: Browser chosen");
            if (openBrowser) openBrowser();
        }
        return false;
    };
}

void Armsx2Frontend::startIntro(Engine& e) {
    for (auto& w : e.windows) w->closing = true;
    e.focusedGameUri.clear();
    seenUri.clear();
    e.variables.clear();
    e.pendingNav.clear();
    introTicks = 0;
}

void Armsx2Frontend::tick(Engine& e) {
    if (introTicks < 0) return;
    // Run before the engine's tick: what is queued here opens at the end of it.
    if (introTicks <= kBgAt) e.bgFade = 0;
    else if (introTicks < kBgAt + kBgFade) { float u = float(introTicks - kBgAt) / kBgFade; e.bgFade = u * u * (3 - 2 * u); }
    else e.bgFade = 1;
    if (introTicks == kHold) {
        // bg.xml opens with fg.xml, as at bn's start (fg.xml would open its own otherwise, which comes
        // and goes until there is a main window); bgFade keeps the nebula back until kBgAt.
        e.pendingNav.push_back({"file:/opt0/bn/script/common/bg.xml", "", 1});
        e.pendingNav.push_back({"file:/opt0/bn/script/system/fg.xml", "", 2});
    } else if (introTicks == kTopAt) {
        e.pendingNav.push_back({"file:/opt0/bn/script/top.xml", "", 0});
    } else if (introTicks == kIntroEnd) {
        // Open in the covers, ready to scroll: the state PSBBN saves when it launches a game, so that
        // game.xml comes back to the cover the player left (mode 0, cover number). Here, the cover of
        // the last game in focus, from the last session.
        e.variables["GameAlbumMode"] = "0";
        e.variables["GameAlbumCurNo"] = std::to_string(coverIndexOf(e, lastGame));
        e.pendingNav.push_back({"file:/opt0/bn/script/game/game.xml", "", 0});
        introTicks = -1;
        e.bgFade = 1;
        return;
    }
    introTicks++;
}

void Armsx2Frontend::adjustDraw(Engine& e, std::vector<DrawItem>& items) {
    if (holding()) { items.clear(); return; }   // black before the start-up (the old windows still close)
    if (inIntro() && introTicks < kHold + kFadeUp) {
        // The header and the clouds come up from black, as the console brings PSBBN up after the HDD OSD.
        float u = float(introTicks - kHold) / kFadeUp;
        u = u * u * (3 - 2 * u);
        DrawItem veil{};
        veil.mvp = mat4::identity();
        veil.tex = 0;
        veil.color[0] = veil.color[1] = veil.color[2] = 0; veil.color[3] = 1 - u;
        const float v[4][3] = {{-1, 1, 0}, {1, 1, 0}, {-1, -1, 0}, {1, -1, 0}};
        for (int k = 0; k < 4; k++) for (int j = 0; j < 3; j++) veil.verts[k][j] = v[k][j];
        items.push_back(veil);
    }
    int browserTex = 0;
    for (auto& d : items) {
        if (!d.tex) continue;
        if (d.tex != browserTex) {
            Texture* t = e.texture(d.tex);
            if (!t || t->source.compare(0, 7, "string:") != 0) continue;
            size_t a = t->source.find_first_not_of(' ', 7), b = t->source.find_last_not_of(' ');
            if (a == std::string::npos || t->source.compare(a, b + 1 - a, "Browser") != 0) continue;
            browserTex = d.tex;
        }
        // The row's text and its shadow: full strength when the menu has focus (alpha .99, shadow .37),
        // half when the covers do (.5, .19). How far it has gone grey decides how much more it fades.
        bool shadow = d.color[0] < 0.01f && d.color[1] < 0.01f && d.color[2] < 0.01f;
        float full = shadow ? 0.37f : 0.99f, grey = shadow ? 0.19f : 0.5f;
        float t = std::clamp((full - d.color[3]) / (full - grey), 0.0f, 1.0f);
        d.color[3] *= 1 - 0.65f * t;
    }
}

void Armsx2Frontend::loadLastGame() {
    if (stateFile.empty()) return;
    if (FILE* f = fopen(stateFile.c_str(), "rb")) {
        char buf[1024];
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        lastGame.assign(buf, n);
        while (!lastGame.empty() && (lastGame.back() == '\n' || lastGame.back() == '\r')) lastGame.pop_back();
    }
}

void Armsx2Frontend::noteFocus(Engine& e) {
    if (e.focusedGameUri == seenUri) return;
    seenUri = e.focusedGameUri;
    const GameEntry* g = e.gameByUri(seenUri);
    if (!g || g->path == lastGame) return;
    lastGame = g->path;
    if (stateFile.empty()) return;
    std::string tmp = stateFile + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "wb")) {
        fwrite(lastGame.data(), 1, lastGame.size(), f);
        fclose(f);
        rename(tmp.c_str(), stateFile.c_str());
    }
}

int Armsx2Frontend::coverIndexOf(Engine& e, const std::string& path) {
    // The covers' order is game.xml's own query; the game is found by its path, so adding or removing
    // games does not move the focus to another one. Cover 0 if it is gone.
    if (path.empty()) return 0;
    const GameEntry* g = nullptr;
    for (auto& x : e.library) if (x.path == path) g = &x;
    if (!g) return 0;
    std::vector<std::vector<std::string>> rows;
    e.execSql("select * from sce_game where content_attr = 0 order by install_date desc", rows);
    for (size_t i = 0; i < rows.size(); i++)
        if (rows[i].size() == 31 && rows[i][14] == g->uri) return (int)i;
    return 0;
}

uint32_t Armsx2Frontend::filterPad(Engine& e, uint32_t pressed) {
    ticks++;
    noteFocus(e);
    if (inIntro()) { prevPad = 0; return 0; }     // nothing to press yet
    uint32_t dir = pressed & (PAD_LEFT | PAD_RIGHT);
    if (dir) {
        if (dir == heldDir && ticks - lastDirTick <= kRepeatGap) holdTicks += ticks - lastDirTick;
        else holdTicks = 0;
        heldDir = dir;
        lastDirTick = ticks;
    } else if (ticks - lastDirTick > kRepeatGap) {
        heldDir = 0;
        holdTicks = 0;
    }
    float target = 1 + (kMaxBoost - 1) * std::min(1.0f, float(holdTicks) / kRampTicks);
    // Up with the hold, and back down within a few frames once it ends, so the last cover settles at
    // PSBBN's own pace.
    boost = target > boost ? target : boost + (target - boost) * 0.25f;
    e.timerBoost = inCollection(e) ? boost : 1;
    if (pendingCircle > 0) {
        pendingCircle--;
        pressed |= PAD_CIRCLE;
    }
    bool fresh = (pressed & PAD_TRIANGLE) && !(prevPad & PAD_TRIANGLE);
    prevPad = pressed;
    if ((pressed & PAD_TRIANGLE) && inCollection(e)) {
        pressed &= ~PAD_TRIANGLE;
        if (fresh) {
            LOGI("armsx2: System Configuration");
            if (openSystemConfig) openSystemConfig();
        }
    }
    return pressed;
}

void Armsx2Frontend::returnFromScreen(Engine&) {
    // Nothing to undo: Circle here would leave the Game Collection altogether.
}

} // namespace bn
