#pragma once

// Spell costs follow the effect scales (specs/003-balance-spell-costs).
namespace SpellCosts {

    // Records the original cost, flags and cost override of every fire, frost and shock spell, and
    // the original taper data of their effects, then derives the prices and each spell's shares.
    // Runs once at kDataLoaded, before TextDes::ApplyDVME_TextTemplates() scales the fire taper;
    // later calls do nothing. Main thread only.
    void CaptureOriginals();

    // Recomputes every managed spell's cost from the cached originals and the current scales and
    // option. Idempotent. Must run on the game's main thread.
    void Apply();
}
