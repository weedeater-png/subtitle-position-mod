# SubtitlePosition

A [ViceHook](https://github.com/0x000NULL/vicehook) ASI plugin for **Grand Theft Auto VI (1.0.2.1)** that lets you adjust the vertical position of in-game subtitles live — shifting dialogue, closed captions, and on-screen translations up or down without disturbing mission objective lines.

---

## Features

- **Live Vertical Adjustment:** Move subtitles smoothly between `-100 px` (lower) and `+700 px` (higher) in `5 px` steps (1080p virtual UI coordinates), with instant relayout as you adjust.
- **Quick Height Presets & Nudges:** Pick from 7 built-in presets (`Very Low -55 px` through `Top +620 px`) or nudge by `±50 px`.
- **Live Subtitle Preview:** Automatically displays a preview subtitle as you move the slider or switch presets (can be toggled or cleared anytime).
- **Subtitles Only:** Targets RAGE's `uiSubtitlesStack` control directly, leaving objective text and other HUD elements untouched.
- **Hot-Reload Safe & Persistent:** Automatically saves settings to `SubtitlePosition.ini`, safely tracks control creation/destruction across UI reloads, and cleans up hooks and previews on unload.

---

## Requirements

- **Game Build:** GTA VI Xbox Series `1.0.2.1`
- **Mod Loader:** [ViceHook](https://github.com/0x000NULL/vicehook) `0.14.0+` (uses `patternFind`, `hookInstall`, `hudSubtitle`, `unloadHandlerRegister`, and ViceMenu)

---

## Installation

1. Copy `SubtitlePosition.asi` into your ViceHook `mods\` directory.
2. Launch the game (or **Hot Reload** plugins in ViceMenu).
3. Open ViceMenu (`F4` or `RB + D-pad Right`) → **Plugins** → **Subtitle Position**.

---

## Configuration

Settings are saved automatically next to the plugin in `SubtitlePosition.ini`:

```ini
[SubtitlePosition]
Enabled=1
OffsetY=0
AutoPreview=1
```

### ViceMenu Options

| Option | Default | Description |
| :--- | :--- | :--- |
| **Custom vertical position** | `On` | Enables or disables custom vertical subtitle offset. |
| **Vertical offset (px, + = up)** | `0 px` | Fine-grained offset from `-100 px` to `+700 px` in `5 px` steps (`+` moves up, `-` moves down). |
| **Height preset** | `Default (0 px)` | Quick presets: `Very Low (-55 px)`, `Low (-30 px)`, `Default (0 px)`, `Raised (+80 px)`, `Higher (+180 px)`, `Center (+380 px)`, `Top (+620 px)`. |
| **Move up +50 px** / **Move down -50 px** | Action | Nudges the vertical offset by `50 px` up or down. |
| **Preview subtitle** / **Clear preview** | Action | Displays or clears a 6-second preview subtitle at the current height. |
| **Auto-preview on change** | `On` | Automatically shows a preview subtitle whenever you change the offset or toggle the mod. |
| **Reset to default (0 px)** | Action | Resets the offset back to `0 px` and saves `SubtitlePosition.ini`. |

---

## How It Works

`SubtitlePosition` resolves 5 unique byte signatures in `game_scarlett_master.exe` (`1.0.2.1`) and hooks RAGE's UI layout pipeline directly:

1. **Vtable & Instance Tracking (`uiSubtitlesStack_ctor`, `fwuiControl_dtor_base`):** Extracts `uiSubtitlesStack`'s vtable address from its constructor and tracks the live `uiSubtitlesStack` and root `UIMovieView` pointers under an `SRWLOCK`, clearing them cleanly if destroyed.
2. **Layout Offset (`fwuiControl_Arrange`):** When `fwuiControl::Arrange` runs on the `uiSubtitlesStack` control, subtracts `OffsetY` from `finalRect.y` (in RAGE UI coordinates, negative `Y` moves upward) before forwarding to the original arrange function.
3. **Instant Live Relayout (`UIMovieView_UpdateLayout` + `fwuiControl_InvalidateArrange`):** When you change the offset in ViceMenu, sets a relayout flag consumed on the UI thread inside `UpdateLayout`, calling `InvalidateArrange` on the subtitle stack so visible subtitles move immediately without flicker.

---

## Building from Source

### Prerequisites

- Windows x64
- Visual Studio 2022 (MSVC x64 C++17 toolset)
- CMake `3.21+`
- ViceHook SDK (`inc/` and `ViceHook.lib`)

### Build Commands

```powershell
cmake -S . -B build -A x64 `
  -DVICEHOOK_INC="C:/path/to/ViceHook/SDK/inc" `
  -DVICEHOOK_LIB="C:/path/to/ViceHook/SDK/lib/ViceHook.lib"

cmake --build build --config Release
```

The compiled plugin will be output to `build\Release\SubtitlePosition.asi`.

---

## License

Licensed under the GNU General Public License v3.0 — see [LICENSE.txt](LICENSE.txt) for details.
