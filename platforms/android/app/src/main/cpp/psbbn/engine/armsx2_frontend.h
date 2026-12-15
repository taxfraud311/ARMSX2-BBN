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
    bool inCollection(const Engine& e) const;
    int pendingCircle = 0;                    // frames of an injected Circle press still to send
    uint32_t prevPad = 0;                     // last tick's bits, so a held Triangle acts once
};

} // namespace bn
