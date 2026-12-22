# Dirt Town - Road Works

Better **grade lines for roads** in Dirt Town, and two keys around them.

![the mod's preview image](assets/preview.webp)

> **Also a showcase.** Besides being useful on its own, this mod shows how a mod uses [Mod Controls](https://github.com/my-name-is-samael/dirttown-mod-controls) (a key with a condition, a gamepad button, a row in the controls HUD) and [Mod Settings](https://github.com/my-name-is-samael/dirttown-mod-settings) (a toggle in the Settings window, shared with a key): read `road_works.cpp` if you write a mod.

## Features
- **Curved grade lines.** The game draws the grade of a road as straight lines between grade sticks. With Road Works the line through the
  sticks is a smooth curve, in the profile (the height) and in the plan (the way the road bends): a coloured line with a short mark
  at every point. The game's own straight lines are hidden while the curves are drawn.
- **Grade reset key.** Puts the selected grade stick back on its **base height**. Default **right mouse button** / gamepad **X (tap)**.
  It is shown in the stick-edit panel of the controls HUD, and can be rebound in Controls > MODS > Road Works.
- **Curved roads on / off.** A toggle in the Settings window (category ROAD WORKS) and a key in Controls > MODS (no default key)
  switch between the curves and the game's straight lines.

In a machine, the curve is drawn only when the game's **Grade grid** setting is **on** (not auto or off) **and** the game shows its grid for that machine (some machines have none). The curve shown is the one of the grade group chosen in the machine (**Level**: none, **Nearest**, or a colour), whether or not you were holding the grade stick when you boarded.

Rules for the game's lines: a group with **no stick** shows no line at all (stick mode and pad mode); a group with exactly **one stick** shows the game's line.

## Requirements
- **[Dirt Town Mod Loader](https://www.nexusmods.com/dirttown/mods/87)** (loader 4.1.1 or newer) on Dirt Town v0.2.0 (game id `8bc760ee0dcf`).
- **[Mod Controls](https://github.com/my-name-is-samael/dirttown-mod-controls)** (the keys) and **[Mod Settings](https://github.com/my-name-is-samael/dirttown-mod-settings)** (the toggle in the Settings window): install both next to this mod.

## Installation
1. Install the [Dirt Town Mod Loader](https://www.nexusmods.com/dirttown/mods/87) and check that the game starts with it.
2. Copy this folder (`road_works`, with its `mod.toml`, DLL and `lang` folder; the `src` folder is only needed to build) into `<Dirt Town>/mods/`. Also install `mod_controls` and `mod_settings` the same way.
3. Start the game. `mods/modloader.log` says what the mod did (its lines start with ` road_works:`).

## Usage
1. Place a stake, put grade sticks on a road: the curve appears through the sticks.
2. Select a stick and press the Grade reset key: the stick goes back to its base height (the mod taps the game's own "mark height" up/down keys
   until the offset is 0, so the game makes the change itself; this takes a moment, and stops with a message if the game does not take the change).
3. Turn the curves off in Settings > ROAD WORKS, or with the Curved roads key, to get the game's lines back.

Grade reset only works **on foot**, **with the stake in hand** and **a stick selected**; otherwise the key is ignored and hidden.

## Configuration
- Keys: Controls page > MODS > Road Works, or `mod_configs/mod_controls.ini` (`road_works.grade_reset`, `road_works.toggle_curves`, plus `.pad`).
- Curves: `mod_configs/mod_settings.ini` (`road_works.curved_roads = 1`). If Mod Settings is missing, the mod falls back to `mod_configs/road_works.ini` (`curved roads = 1`).

## Limits
- The curves and lines are drawn **over** the picture (an overlay): they are **not hidden behind the character or the machines**.
- The road width / corridor is not drawn along the curve in the plan, only the centre line.
- Grade reset works by sending the game's own height keys and gives up after 8 s if the stick does not reach its base height.
- The gamepad key needs an XInput pad.

## Compatibility
The mod hooks the game at fixed addresses found in **one build** of Dirt Town (game id `8bc760ee0dcf`, v0.2.0). On another build it
switches itself off and says why in `mods/modloader.log` instead of hooking the wrong code. After a game update it may need to be checked again.

## Languages
The texts are in `lang/en.txt` (the source) and `lang/fr.txt`, as lines `key = text`. The language is the game's own setting; a text
missing from a language is shown in English. To add a language, copy `en.txt` to `<language>.txt` (`de.txt`, `es.txt`...) and
translate what is after each `=`; pull requests are welcome.

## Troubleshooting
- No curve: check `mods/modloader.log` for `road_works:` lines (`hook ... in`) and that the Curved roads toggle is on.
- Grade reset does nothing: the stake must be in hand and a stick selected; see `grade reset:` lines in the log.
- Two lines at once: the toggle may be off or the group has exactly one stick (the game's line is shown then).

## Uninstall
Delete the folder from `<Dirt Town>/mods/`. The settings files in `<Dirt Town>/mod_configs/` can stay or go; nothing is written to the game's own files.

## Building from source
This repository is meant to live as the `src` folder of the mod's own folder (`<Dirt Town>/mods/road_works/src`), but it builds anywhere.

1. Install Visual Studio with the C++ desktop tools (MSVC, x86-64).
2. Copy **`modloader.h`** from the Dirt Town Mod Loader SDK (`sdk/modloader.h` in the loader's package) to `include/modloader.h`:
   the file belongs to the loader and is not part of this repository.
3. Run `build.bat` (the result is in `dist/road_works/`: the DLL, `mod.toml` and `lang/`), or `build.bat deploy` to put it straight in the
   parent folder. If Visual Studio is not in its default place, set the `VCVARS` environment variable to your `vcvars64.bat` first.

`third_party/imgui` is Dear ImGui 1.92.9 (docking branch, MIT): the game is built with that version and the loader draws in the game's own ImGui context, so the version must match. `imconfig_game.h` there is the loader's build configuration.

Layout: `road_works.cpp` (the mod), `include/` (headers of the libraries it talks to, Dear ImGui in `third_party/imgui`), `lang/` (texts), `mod.toml` (the loader's manifest).

## AI disclosure
This mod was written with the help of an AI assistant (Anthropic's Claude, through Claude Code): the code, the documentation and the translations were drafted by the AI, from my requests, game analysis and feedback. I reviewed and tested the result in the game, but it may still contain mistakes: please report any problem you find.

## License
GPL-3.0, see [LICENSE](LICENSE).

## Support
If you enjoy this mod, you can support my work by buying me a coffee. It is never expected, and the mod stays free either way. Thank you!

<p align="center">
  <a href="https://buymeacoffee.com/TontonSamael"><img src="assets/buymeacoffee.png" alt="Buy me a coffee" width="200"></a>
</p>
