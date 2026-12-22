// mod_settings.h: how a mod adds settings to the game's Settings window through the Mod Settings library (mods\mod_settings).
// One library owns the hook at the end of the Settings window, so any number of mods can add categories without clashing.
//
// 1. Simple entries (the library draws them in the game's own style, keeps the value in mod_configs/mod_settings.ini):
//      static MSEntry e = { "simple_sprint", "SIMPLE SPRINT", "sprint_speed", "Sprint speed", "How many times faster you walk while sprinting.",
//                           MS_SLIDER, 1.5f, 5.0f, 2.0f, 0.1f, "x%.1f", 0, 0 };
//      if (!done) done = MS_Register(&e);            // each frame, or in a short thread, until it returns 1 (the library may load after you)
//      float v = MS_Get("simple_sprint", "sprint_speed", 2.0f);   // whenever you need it; cheap
// Texts are translated from mods\<your mod>\lang\<language>.txt (pairs of lines "> English" / "< translation"); see mod_i18n.h.
// 2. Your own section: draw with the game's widgets yourself (see mod_src\advanced_settings).
//      MS_RegisterSection("my_mod", "MY SECTION", DrawFn);   // DrawFn(const MSFrame*) runs inside the Settings window, after the others
#pragma once
#include <windows.h>
#include <psapi.h>
enum { MS_TOGGLE = 0, MS_SLIDER = 1, MS_CHOICE = 2 };
typedef struct MSEntry {
    const char* mod;          // your mod's folder name
    const char* category;     // the heading in the Settings window, capitals: "SIMPLE SPRINT". Entries with the same category share one heading.
    const char* id;           // unique within your mod
    const char* label;
    const char* description;  // a small grey line under the row, or 0
    int kind;                 // MS_TOGGLE (value 0 / 1), MS_SLIDER, MS_CHOICE (value = the index of the name)
    float min, max, def;      // slider range and the default (a toggle: 0 or 1; a choice: an index)
    float step;               // slider: snap to multiples of this (0 = free)
    const char* fmt;          // slider: the value in the label, printf style: "x%.1f", "%.0f m"; 0 = "%.2f"
    const char* const* names; // choice: the names; 
    int nnames;               // choice: how many
} MSEntry;
// What the game gives a section while it draws (read-only for you; pass it back to the game's UI functions):
typedef struct MSFrame { float *W, *rowH, *scale; void** dl; unsigned char* col; } MSFrame;
typedef void (*MSDrawFn)(const MSFrame*);
#ifndef MS_LIBRARY
// The library is found among the loaded modules: by its file name, else by its exports, because with the loader's hot reload
// the DLLs are loaded from renamed copies (mod_settings.1.dll).
static __inline HMODULE MS__Lib(void) {
    static HMODULE lib; static DWORD tried;
    HMODULE m = 0, mods[1024]; DWORD need = 0, i, n, now;
    if (lib && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)lib, &m) && m == lib) return lib;
    lib = GetModuleHandleA("mod_settings.dll"); if (lib) return lib;
    now = GetTickCount(); if (tried && now - tried < 500) return 0;      // not installed: do not search at every call
    tried = now | 1;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return 0;
    n = need / sizeof mods[0]; if (n > 1024) n = 1024;
    for (i = 0; i < n; i++) if (GetProcAddress(mods[i], "MS_Register")) { lib = mods[i]; break; }
    return lib;
}
static __inline FARPROC MS__Proc(const char* name) { HMODULE m = MS__Lib(); return m ? GetProcAddress(m, name) : 0; }
static __inline int MS_Register(const MSEntry* e) { typedef int (*F)(const MSEntry*); F f = (F)MS__Proc("MS_Register"); return f ? f(e) : 0; }
static __inline float MS_Get(const char* mod, const char* id, float fallback) { typedef float (*F)(const char*, const char*, float); F f = (F)MS__Proc("MS_Get"); return f ? f(mod, id, fallback) : fallback; }
static __inline int MS_RegisterSection(const char* mod, const char* heading, MSDrawFn fn) { typedef int (*F)(const char*, const char*, MSDrawFn); F f = (F)MS__Proc("MS_RegisterSection"); return f ? f(mod, heading, fn) : 0; }
static __inline int MS_Set(const char* mod, const char* id, float v) { typedef int (*F)(const char*, const char*, float); F f = (F)MS__Proc("MS_Set"); return f ? f(mod, id, v) : 0; }
static __inline const char* MS_Tr(const char* mod, const char* text) { typedef const char* (*F)(const char*, const char*); F f = (F)MS__Proc("MS_Tr"); return f ? f(mod, text) : text; }
#endif
