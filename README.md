<p align="center">
  <img src="assets/LogoSage2019Plus.png" alt="Pizza Tower '19 Plus: SAGE Demo Vita" width="240">
</p>

<p align="center">
  An unofficial port of <strong>Pizza Tower '19 Plus: SAGE Demo (v1.0.3)</strong> for the PlayStation Vita.
</p>

<p align="center">
  <img src="assets/Sage2019VitaPlus.png" alt="Pizza Tower '19 Plus: SAGE Demo on PlayStation Vita" width="850">
</p>

<p align="center">
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases">Releases</a> ·
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/issues">Report an issue</a> ·
  <a href="https://github.com/ButterscotchRunner/Butterscotch">Butterscotch</a>
</p>

PizzaTowerSage2019Mod2024Vita runs the Windows GameMaker 2023+ data of **Pizza Tower '19 Plus: SAGE Demo** through a specialized, PlayStation Vita-focused build of [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch), powered by [VitaGL](https://github.com/Rinnegatamante/vitaGL) and the Modern-GL renderer. The port adds native PlayStation Vita controls recognized directly as a PlayStation gamepad from startup, OpenAL + FMOD Studio event streaming, compressed BPAK v1 archive loading, SGX543-compliant BC3-aware palette-swapping shaders, native C fast-paths for Juju Adams' Input 7.0 and enemy physics, and a custom 60 FPS scooter loading screen.

> [!IMPORTANT]
> This repository and its releases do **not** include the proprietary game assets of *Pizza Tower* or *Pizza Tower '19 Plus*. You must obtain the free PC release from the official [Pizza Tower '19 Plus: SAGE 2024 Demo](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo) page on itch.io. The VPK cannot run by itself: the user's game data must be prepared and copied to `ux0:data/pt19plus/`.

## Project Status

<div align="center">
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases"><img src="https://img.shields.io/github/downloads/WolffsRoom/PizzaTowerSage2019Mod2024Vita/total?style=for-the-badge&color=blue&logo=github" alt="Downloads"></a>
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases/latest"><img src="https://img.shields.io/github/v/release/WolffsRoom/PizzaTowerSage2019Mod2024Vita?style=for-the-badge&color=brightgreen&logo=github" alt="Release"></a>
  <br>
  <img src="https://img.shields.io/badge/OVERALL_PROGRESS-90%25-brightgreen?style=for-the-badge" alt="Progress">
  <a href="https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo"><img src="https://img.shields.io/badge/SOURCE-PC%2FITCH.IO-fa5c5c?style=for-the-badge&logo=itchdotio&logoColor=white" alt="Source: Pizza Tower '19 Plus: SAGE 2024 Demo"></a>
  <img src="https://img.shields.io/badge/STATE-PLAYABLE-brightgreen?style=for-the-badge" alt="State">
</div>

---

The current test build is **v0.18-test**, based on **Pizza Tower '19 Plus: SAGE Demo (v1.0.3)** (GameMaker 2023+ / WAD17). It is playable on real PlayStation Vita hardware with VitaGL acceleration, full audio, working in-game options and save management, and zero GPU crashes.

Explore the reworked Snicksoft Hub and every playable stage from the SAGE 2024 Demo:
- **Burried Pizza Ruins** (Tutorial)
- **Archaic Entry**
- **Pizzascape**
- **Ancient Cheese**
- **Bloodsauce Dungeon**
- **Dragon's Lair** (Bonus / Boss Stage)

**Working in the current build:**
- Complete intro cutscene, Snicksoft Hub, NPC dialogue, badges, Cowboy Tasks, Pizza Time escape, and rank screen;
- Smooth VitaGL hardware rendering with 180 MiB BC3/RGBA4444 texture residency, zero-FBO deferred scissor-replay for HUD ticker surfaces, and camera frustum tile/sprite culling;
- Native PlayStation gamepad recognition from boot via Juju Adams' Input 7.0 (`ps4` profile), showing PlayStation button prompts immediately without requiring manual switching;
- SGX543-compliant `shd_pal_swapper` and `shd_pal_premultiply` shaders covering all 18 in-game palettes with BC3 edge-interpolation cleanup (clean SAGE Blue Peppino, Cheeseslimes, Weenie Squires, Combo Bar, and NPCs);
- OpenAL + custom FMOD Studio wrapper mapping all 242 audio events with low-overhead OGG music streaming;
- Working in-game Options menu (with live values and animated TV background), native Pause menu, and Delete Save Data functionality;
- Custom 60 FPS threaded loading screen featuring Blue Peppino riding his scooter left-to-right across the grass with percentage progress in `spr_thinfont`;
- Dedicated LiveArea presence (`PT19PLUS1`) with custom icon, background, startup graphic, and 13-page digital manual.

---

## Screenshots

<p align="center">
  <img src="assets/screenshots/2026-11-30-231547-078126.png" alt="Pizza Tower '19 Plus Vita - Title Screen" width="48%">
  <img src="assets/screenshots/2026-11-30-231603-761473.png" alt="Pizza Tower '19 Plus Vita - Scooter Transition" width="48%">
</p>

<p align="center">
  <img src="assets/screenshots/2026-11-30-231619-877293.png" alt="Pizza Tower '19 Plus Vita - Tutorial with PlayStation Prompts" width="48%">
  <img src="assets/screenshots/2026-11-30-231730-114357.png" alt="Pizza Tower '19 Plus Vita - Snicksoft Hub (Pizzascape Portal)" width="48%">
</p>

<p align="center">
  <img src="assets/screenshots/2026-11-30-231746-480723.png" alt="Pizza Tower '19 Plus Vita - Pizzascape Entrance & HUD" width="48%">
  <img src="assets/screenshots/2026-11-30-231811-118315.png" alt="Pizza Tower '19 Plus Vita - Pizzascape Gameplay & Combo" width="48%">
</p>

<p align="center">
  <img src="assets/screenshots/2026-11-30-231624-315482.png" alt="Pizza Tower '19 Plus Vita - Pause Menu" width="48%">
  <img src="assets/screenshots/2026-11-30-231552-333458.png" alt="Pizza Tower '19 Plus Vita - Options Menu" width="48%">
</p>

---

## Controls

Pizza Tower '19 Plus uses Juju Adams' Input 7.0 framework and automatically boots with the PlayStation Vita recognized as a native PlayStation gamepad (`ps4` layout). Bindings can also be customized inside the in-game Options menu.

<div align="center">

| PS Vita Input | Glyph | Input 7.0 Binding | Action |
| :--- | :---: | :--- | :--- |
| **D-Pad** | <img src="assets/ps4_glyphs/dpad.png" height="24" alt="D-Pad"> | Directional (`dpad up/down/left/right`) | Move Peppino, duck/groundpound (**Down**), enter doors & portals (**Up**), charge Super Jump (**Up** while running), navigate menus |
| **Left Stick** | <img src="assets/ps4_glyphs/dpad.png" height="24" alt="Left Stick"> | Left Thumbstick (`thumbstick l`) | Analog movement, crouch/groundpound, Super Jump |
| **Cross** | <img src="assets/ps4_glyphs/cross.png" height="24" alt="Cross"> | `gamepad face south` | Jump, confirm in menus |
| **Square** | <img src="assets/ps4_glyphs/square.png" height="24" alt="Square"> | `gamepad face west` | Grab / Dash Attack |
| **Circle** | <img src="assets/ps4_glyphs/circle.png" height="24" alt="Circle"> | `gamepad face east` | Taunt / Parry, cancel/back in menus |
| **L / L1** | <img src="assets/ps4_glyphs/l1.png" height="18" alt="L1"> | `gamepad shoulder l` / `trigger l` | Shoot / Throw |
| **R / R1** | <img src="assets/ps4_glyphs/r1.png" height="18" alt="R1"> | `gamepad shoulder r` / `trigger r` | Mach Dash / Run |
| **Start** | <img src="assets/ps4_glyphs/start.png" height="18" alt="Start"> | `gamepad start` | Pause / resume gameplay, open pause menu |
| **Select** | <img src="assets/ps4_glyphs/select.png" height="18" alt="Select"> | `gamepad select` | Pause / secondary menu confirm |

</div>

---

## Changes and Improvements over Original PC Mod

Engineering a modern **GameMaker 2023+ (WAD17)** mod with FMOD Studio, Input 7.0, and 67 large texture pages to run smoothly on PlayStation Vita required deep engine and renderer work:

### 1. Isolated Application Environment and Title ID (`PT19PLUS1`)
* **Dedicated Title ID**: Uses Title ID `PT19PLUS1` so it installs cleanly alongside both the original *Pizza Tower SAGE 2019* port (`PTSAGE001`) and the full *Pizza Tower* port without sharing saves or assets.
* **Compact BPAK v1 Storage**: All runtime data lives under `ux0:data/pt19plus/` and supports both packed `.pak` archives (recommended for fast Vita I/O and minimal SD overhead) and loose files:
  * Game & audio archive: `ux0:data/pt19plus/pt19plus_data.pak`
  * Prepared GPU textures archive: `ux0:data/pt19plus/pt19plus_tex.pak`
  * Embedded runtime overrides: `app0:assets/pt19plus_patch.pak`
  * Saved games & config: `ux0:data/pt19plus/save/`
  * Execution log: `ux0:data/pt19plus/pt19plus.log`
* **Custom LiveArea & Digital Manual**: Includes bespoke LiveArea artwork (`icon0.png`, `pic0.png`, `bg0.png`, `startup.png`) and a 13-page digital manual accessible from the LiveArea screen.

### 2. GameMaker 2023+ (WAD17) VM & Builtin Compatibility
* **Modern `string()` Formatting**: Implemented GM 2023+ multi-argument placeholder formatting (`{0}`, `{1}`, escaped `{{`/`}}`) in `builtin_string`, fixing blank or zeroed option labels and sliders throughout the Options menu.
* **Exact `Dup.v` & Binary Arithmetic Typing**: Fixed binary arithmetic and bitwise opcodes (`Add`, `Sub`, `Mul`, `Div`, `Rem`, `Mod`, `And`, `Or`, `Xor`, `Shl`, `Shr`) to push their true GML bytecode result type so `Dup.v` slot accounting stays balanced — resolving crashes in `StackedOption` menus such as `DELETE SAVE DATA`.
* **Null-Safe `tilemap_*` & Recursive Save Cleanup**: Added bounds/null guards for `tilemap_get*`/`tilemap_set*` (preventing C2-12828 crashes during room transitions like `entry_5`) and implemented safe recursive directory deletion scoped strictly to `ux0:data/pt19plus/save/`.

### 3. VitaGL Modern-GL Performance & Zero-Thrash Texture Residency
* **180 MiB Resident Texture Budget**: Pre-baked `2048×2048` sprite sheets use hardware **BC3 (DXT5)** compression (4 MiB per page) while smaller UI/tile pages use `RGBA4444`, all served from `pt19plus_tex.pak`. Raising the PT19+ resident budget to 180 MiB and protecting pages `< 4 MiB` from eviction eliminates mid-level texture thrashing (`ev=0, up=0`).
* **Zero-FBO Deferred Scissor-Replay for Tiny GUI Surfaces**: Small per-frame surfaces such as the `320×32` HUD news ticker (`newssurf`) are replayed directly into the active framebuffer with hardware `glScissor` clipping, avoiding costly SGX543 tile-buffer FBO switches on every frame.
* **Frustum-Culled Tilemaps & Sprites**: Exact camera-frustum bounds (`guard = 0`) in `Runner_drawTileLayer` plus axis-aligned culling in `glDrawSprite` and `glDrawSpritePart` eliminate hundreds of off-screen quads per frame in large stages such as `medieval_1` and `medieval_2`.

### 4. Native C Fast-Paths for Input 7.0 & Level Physics
* **Input 7.0 Acceleration & Gamepad-First Boot**: Native C implementations of `__input_player_tick_sources`, `__input_hotswap_tick`, `input_check*`, `input_gamepad_is_connected`, `gamepad_get_device_count`, and verb-state `__clear` cut per-frame input VM overhead dramatically and automatically activate PlayStation (`ps4`) gamepad prompts on boot.
* **Collision & Shader Fast-Paths**: Native C implementations of `scr_solid`, `scr_solid_player`, `check_slope_player`, `scr_collide_enemy`, `pal_swap_set`, `wave`, `object_is_parent_or_ancestor`, and `ext_buffer_pack` significantly reduce CPU `step` time on the Vita's ARM Cortex-A9.

### 5. SGX543-Compliant Shaders & BC3-Proof Palette Swapping
* **Full Custom Shader Suite**: All 20+ mod shaders (`shd_pal_swapper`, `shd_pal_premultiply`, `shd_premultiply`, `shd_sdf_premultiply`, `shd_darktile`, `shd_twotone`, `shd_colorflash`, `shd_hit`, `shd_mask`, `shd_wind`, `shd_panicbg`, `shd_blackoutline`, `shd_whiteoutline`, etc.) compile cleanly on `SceShaccCg`.
* **BC3 Yellow-Edge Cleanup**: Because BC3 4×4 block interpolation blends key yellow pixels with adjacent outlines, white shirts, and skin tones, `PT19_INLINE_PALETTE_BODY` combines exact key matching with luminance-preserving yellow-to-target hue remapping across Peppino (`spr_peppalette`), Cheeseslimes (`palette_cheeseslime`), Weenie Squires (`spr_weeniesquirepalette`), and the Combo Bar (`spr_combobar_palette`), eliminating yellow compression blotches across sprites and NPCs.

### 6. OpenAL + FMOD Studio Audio Pipeline
* Replaces the PC FMOD Studio DLL with a native Vita C wrapper mapping all **242** FMOD events, streaming compressed OGG music tracks cleanly through OpenAL while caching short WAV sound effects with automatic volume/pause synchronization.

### 7. Custom 60 FPS Animated Scooter Loading Screen
* Parses `data.win` asynchronously on a background thread while rendering a 60 FPS parallax loading scene with Blue Peppino riding his scooter from left to right at native in-game size (`100×100`), displaying percentage progress in the game's `spr_thinfont` font along with build credits and version tag.

---

## Requirements

- A PlayStation Vita running HENkaku / Enso on firmware 3.60 or 3.65;
- [kubridge](https://github.com/bythos14/kubridge) plugin installed;
- [FdFix](https://github.com/TheOfficialFloW/FdFix) plugin installed (or equivalent rePatch file-descriptor handling);
- `libshacccg.suprx` runtime shader compiler installed (via ShaRKBR3ED / VitaDB);
- The free PC build of **Pizza Tower '19 Plus: SAGE Demo (v1.0.3)** downloaded from [itch.io](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo).

---

## Download Instructions

You will need both the Vita port VPK and the prepared game data from the free PC release:

<div align="center">

| File | Description | Source |
| :--- | :--- | :---: |
| **`PizzaTower19Plus-v0.18-test.vpk`** | PlayStation Vita executable, runtime shaders, loading assets, LiveArea, and digital manual. | [Download VPK](https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases/latest) |
| **Game Data (`pt19plus_data.pak` & `pt19plus_tex.pak`)** | Game data, audio, and Vita-prepared textures built from your copy of the free PC mod. | [Pizza Tower '19 Plus: SAGE 2024 Demo](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo) |

</div>

### Step-by-Step Guide:
1. **Download the Port:** Grab the latest `PizzaTower19Plus-v0.18-test.vpk` from [GitHub Releases](https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases/latest).
2. **Download the PC Mod:** Download the free **Pizza Tower '19 Plus: SAGE 2024 Demo (v1.0.3)** from [itch.io](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo).
3. **Prepare the Vita Data Archives:** Convert/prepare the extracted game assets into `data-vita/` and pack the two `.pak` archives with:
   ```bash
   python scripts/pack-pt19plus-pak.py
   ```
   This produces `pt19plus_data.pak` and `pt19plus_tex.pak`.

---

## Installation Guide

1. Install `PizzaTower19Plus-v0.18-test.vpk` on your PS Vita using **VitaShell**.
2. Connect your PS Vita to your PC (via USB or FTP in VitaShell).
3. Create the folder `ux0:data/pt19plus/` on your Vita memory card if it does not already exist.
4. Copy the two packed data archives into `ux0:data/pt19plus/`:
   ```text
   ux0:data/pt19plus/pt19plus_data.pak
   ux0:data/pt19plus/pt19plus_tex.pak
   ```
   *(Loose unpacked files in `ux0:data/pt19plus/` are also supported, though `.pak` archives load faster and avoid small-file SD card overhead.)*
5. Close VitaShell and launch **Pizza Tower '19 Plus: SAGE Demo** directly from the LiveArea!

---

## Building from Source

To compile the PlayStation Vita executable and package the VPK using the VitaSDK Docker container:

```powershell
./scripts/build-pt19plus-vpk.ps1
```

The output VPK will be generated in:
```text
artifacts/current/PizzaTower19Plus-v0.18-test.vpk
```

---

## Technology Stack

```text
Pizza Tower '19 Plus SAGE Demo (PC/itch.io)
                    ↓
  BPAK v1 Archives (pt19plus_data.pak + pt19plus_tex.pak)
                    ↓
    OpenAL + Native FMOD Studio Event Wrapper
                    ↓
     Custom Butterscotch Vita Runner (WAD17)
                    ↓
   GameMaker VM + Native C Input 7.0 & Physics Fast-Paths
                    ↓
   VitaGL Modern-GL (PowerVR SGX543, BC3 + Inline Palettes)
                    ↓
   PlayStation Vita Display, Audio & Native Controls
```

PizzaTowerSage2019Mod2024Vita does not emulate Windows and does not execute the PC binary. It natively interprets the GameMaker 2023+ bytecode through an optimized C/C++ runner tailored to PlayStation Vita hardware.

---

## Credits

- **[Tour De Pizza](https://twitter.com/PizzaTowerGame)** - creators of *Pizza Tower*.
- **[PTPTeam Jr](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo)** - creators of *Pizza Tower '19 Plus: SAGE Demo*.
- **[SAGE](https://sonicfangameshq.com/SAGE/)** - Sonic Amateur Games Expo for hosting both the 2019 original demo and the 2024 showcase.
- **[Juju Adams & Alynne Keith](https://github.com/offalynne/Input)** - creators of Input 7.0 used by the mod.
- **[Butterscotch](https://github.com/ButterscotchRunner/Butterscotch)** and contributors - open-source GameMaker runner foundation.
- **[VitaGL](https://github.com/Rinnegatamante/vitaGL)** by Rinnegatamante - OpenGL acceleration for PS Vita.
- **[VitaSDK](https://vitasdk.org/)** and the PlayStation Vita homebrew development community.
- **[UndertaleModTool](https://github.com/UnderminersTeam/UndertaleModTool)** - bytecode analysis and data validation.

Gemini was used as a development assistant for diagnostics, implementation support, project organization, and technical documentation. All changes remain subject to project review and real-hardware testing.

---

## License and Legal Notice

Butterscotch is distributed under the Mozilla Public License 2.0. Modified source files remain available under the same license, with their original notices preserved.

*Pizza Tower*, Peppino Spaghetti, characters, audio, and game assets are the intellectual property of Tour De Pizza; *Pizza Tower '19 Plus* custom content belongs to PTPTeam Jr and its contributors. This is an unofficial, non-commercial fan port, not affiliated with or endorsed by Tour De Pizza or PTPTeam Jr. It does not distribute proprietary game assets.
