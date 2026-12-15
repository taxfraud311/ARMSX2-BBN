#include "armsx2_frontend.h"
#include "log.h"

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

uint32_t Armsx2Frontend::filterPad(Engine& e, uint32_t pressed) {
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
