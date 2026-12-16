// PSBBN as ARMSX2's PS2 Mode frontend: the Game Collection retargeted onto ARMSX2's own screens.
//  - The album menu's "Disc" row is relabelled "Browser"; choosing it opens PS2 Mode's Browser
//    (memory cards, Audio CD, DVD Video) instead of PSBBN's disc page.
//  - Triangle opens PS2 Mode's System Configuration instead of PSBBN's Options menu; its hint is
//    relabelled to match.
//  - Games come from ARMSX2's library (setGameLibrary), launched through ARMSX2 itself.
// Only the scripts' behaviour is redirected: the user's PSBBN files are read as they are.
#pragma once
#include <functional>
#include "engine.h"

namespace bn {

struct Armsx2Frontend {
    std::function<void()> openBrowser;        // PS2 Mode's Browser, on its memory cards
    std::function<void()> openSystemConfig;   // PS2 Mode's System Configuration
    // Pad bits the frontend takes before the scripts see them (Triangle); returns the bits left.
    uint32_t filterPad(Engine& e, uint32_t pressed);
    // Back from one of ARMSX2's screens: the album menu takes focus again, as Circle leaves the disc page.
    void returnFromScreen(Engine& e);
    void install(Engine& e);
    // The finished draw list: while the covers have focus the album menu's rows go grey, and "Browser"
    // (which leaves the Collection) is greyed further than PSBBN does, so the open row stands out.
    void adjustDraw(Engine& e, std::vector<DrawItem>& items);
    bool inCollection(const Engine& e) const;
    // PSBBN's own start-up, staged as the console shows it after the HDD OSD (reference: "Launch PSBBN",
    // 1:01-1:07): black, then the header and the clouds come up, then top.xml brings in the ring logo
    // and the white flash; as the flash ends, where the top menu's text would come in, the Game
    // Collection opens instead. Each window opens from nothing, as when bn starts: so it plays the same
    // on every entry into PS2 Mode (top.xml keeps its place in aval values, which are cleared too).
    void startIntro(Engine& e);
    void tick(Engine& e);
    bool inIntro() const { return introTicks >= 0; }
    // Still black: the engine is not run and nothing is drawn.
    bool holding() const { return introTicks >= 0 && introTicks < kHold; }
    static constexpr int kHold = 30;          // ticks of black after the boot's own black
    static constexpr int kFadeUp = 20;        // the header and the footer come up on black (fg.xml)...
    static constexpr int kBgAt = kHold + 40;  // ...then the nebula (bg.xml, open since kHold) fades in
    static constexpr int kBgFade = 40;        // and fades in
    static constexpr int kTopAt = kBgAt + kBgFade + 39; // top.xml: its logo shows ~27 ticks on, 1.1 s after the nebula
    static constexpr int kIntroEnd = kTopAt + 182; // the top menu's text would come in at 186
    int introTicks = -1;
    // The last game in focus in the Collection (its library path), kept in stateFile across launches;
    // the start-up opens the covers on it.
    std::string stateFile;
    std::string lastGame;
    std::string seenUri;
    void loadLastGame();
    void noteFocus(Engine& e);
    int coverIndexOf(Engine& e, const std::string& path);
    // Inertia for the covers: Left or Right pressed again and again (a held pad's repeats) runs the
    // scroll's timer faster the longer it goes on, so a long Collection goes by quickly; it eases back
    // as soon as the presses stop.
    static constexpr int kRepeatGap = 12;     // ticks between presses that still count as one hold
    static constexpr int kRampTicks = 90;     // held this long: the fastest
    static constexpr float kMaxBoost = 4;
    uint32_t heldDir = 0;
    int ticks = 0, lastDirTick = -1000, holdTicks = 0;
    float boost = 1;
    int pendingCircle = 0;                    // frames of an injected Circle press still to send
    uint32_t prevPad = 0;                     // last tick's bits, so a held Triangle acts once
};

} // namespace bn
