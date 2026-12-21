// mod_controls.h: how a mod adds a key to Dirt Town through the Mod Controls library (mods\mod_controls).
// The library reads the key (from mod_configs/mod_controls.ini, the player's choice), calls your function when it goes
// down, and only while your is_active says the control makes sense right now. No game table is touched.
//
//   static void GradeReset(void* user) { ... }                     // runs on the frame thread, once per press
//   static int  CanReset(void* user)   { return stakeInHand; }     // asked every frame; 0 = the key is ignored (and not shown)
//   // each frame until it returns 1 (the library may load after your mod):
//   static MCControl c = { "road_works", "grade_reset", "Grade reset", "Put the selected stick back on its base height.",
//                          "ON FOOT", "Mouse2", GradeReset, CanReset, 0, 1, "X (tap)" };
//   if (!done) done = MC_Register(&c);
#pragma once
#include <windows.h>
typedef struct MCControl {
    const char* mod;          // your mod's folder name; with id it makes the unique name "mod.id"
    const char* id;           // "grade_reset"
    const char* label;        // shown to the player: "Grade reset"
    const char* description;  // one line
    const char* category;     // "ON FOOT", "MACHINES"...
    const char* default_key;  // "Mouse2", "F9", "Ctrl+G", "Up or O", "none"
    void (*on_press)(void* user);
    int (*is_active)(void* user);   // may be 0 = always active
    void* user;
    int hud;                  // where it shows in the game's controls HUD while active: 0 nowhere, 1 = the grade stick panel (Set height / Done...)
    const char* default_pad;  // gamepad button: "X", "X (tap)" (fires on a short press), "LB or RB", "d-pad up", "LT", "Back", "LS click"...; 0 or "none"
} MCControl;
#ifndef MC_LIBRARY
typedef int (*MC_RegisterFn)(const MCControl*);
typedef int (*MC_HeldFn)(const char* mod, const char* id);
typedef int (*MC_KeyNameFn)(const char* mod, const char* id, char* out, int n);
// 1 = registered (the library copies the strings: keep them alive anyway), 0 = the library is not loaded yet, try again next frame.
static __inline int MC_Register(const MCControl* c) {
    HMODULE m = GetModuleHandleA("mod_controls.dll"); if (!m) return 0;
    MC_RegisterFn f = (MC_RegisterFn)GetProcAddress(m, "MC_Register"); return f ? f(c) : 0;
}
// 1 while the control's key or button is held down and its is_active says yes (for hold actions such as sprint)
static __inline int MC_Held(const char* mod, const char* id) {
    HMODULE m = GetModuleHandleA("mod_controls.dll"); if (!m) return 0;
    MC_HeldFn f = (MC_HeldFn)GetProcAddress(m, "MC_Held"); return f ? f(mod, id) : 0;
}
// the key as the player set it, for on-screen text: "Mouse2"; "" when off
static __inline int MC_KeyName(const char* mod, const char* id, char* out, int n) {
    HMODULE m = GetModuleHandleA("mod_controls.dll"); if (!m) { if (n) out[0] = 0; return 0; }
    MC_KeyNameFn f = (MC_KeyNameFn)GetProcAddress(m, "MC_KeyName"); return f ? f(mod, id, out, n) : 0;
}
#endif

