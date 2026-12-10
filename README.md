<p align="center">
  <img src="assets/LogoSage2019Plus.png" alt="Pizza Tower '19 Plus: SAGE Demo Vita" width="190">
</p>

<p align="center">
  <em>An unofficial port of <strong>Pizza Tower '19 Plus: SAGE Demo</strong> for the PlayStation Vita.</em>
</p>

<p align="center">
  <img src="assets/Sage2019VitaPlus.png" alt="Pizza Tower '19 Plus: SAGE Demo on PlayStation Vita" width="850">
</p>

<p align="center">
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases">Releases</a> ·
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/issues">Report an issue</a> ·
  <a href="https://github.com/ButterscotchRunner/Butterscotch">Butterscotch</a>
</p>

<div align="center">
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases"><img src="https://img.shields.io/github/downloads/WolffsRoom/PizzaTowerSage2019Mod2024Vita/total?style=for-the-badge&color=blue&logo=github" alt="Downloads"></a>
  <a href="https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases/latest"><img src="https://img.shields.io/github/v/release/WolffsRoom/PizzaTowerSage2019Mod2024Vita?style=for-the-badge&color=brightgreen&logo=github" alt="Release"></a>
  <a href="https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo"><img src="https://img.shields.io/badge/SOURCE-PC%2FITCH.IO-fa5c5c?style=for-the-badge&logo=itchdotio&logoColor=white" alt="Source: Pizza Tower '19 Plus: SAGE 2024 Demo"></a>
  <img src="https://img.shields.io/badge/STATE-PLAYABLE-brightgreen?style=for-the-badge" alt="State">
</div>

## About

An unofficial PlayStation Vita port of the [Pizza Tower '19 Plus: SAGE Demo](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo), built on a customized [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch) runner with [vitaGL](https://github.com/Rinnegatamante/vitaGL).


## Features

- Native PlayStation controls with customizable bindings
- Hardware accelerated rendering with BC3 and RGBA4444 textures
- Optimized GameMaker runtime, collision handling and palette shaders
- OpenAL audio with FMOD event support
- Custom loading screen, LiveArea and digital manual
- Save support, trophies (requires NoTrpDrm) and optional Brazilian Portuguese translation

## Game Content

Explore the reworked Snicksoft Hub and stages of the SAGE demo, including Buried Pizza Ruins, Archaic Entry, Pizzascape, Ancient Cheese, Bloodsauce Dungeon and Dragon's Lair.

The port includes NPC dialogue, badges, Cowboy Tasks, Pizza Time, rank screens and in-game options.

## Requirements

- A PlayStation Vita running HENkaku / Enso on firmware 3.60 or 3.65;
- [kubridge](https://github.com/bythos14/kubridge) plugin installed;
- [FdFix](https://github.com/TheOfficialFloW/FdFix) plugin installed (or equivalent rePatch file-descriptor handling);
- `libshacccg.suprx` runtime shader compiler installed (using ShaRKBR3ED / VitaDB);

## Installation

1. Download the VPK and `pt19plus.zip` from [GitHub Releases](https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita/releases/latest).
2. Install the VPK using VitaShell.
3. Extract the ZIP to `ux0:data/`. The resulting folder should be `ux0:data/pt19plus/`.
4. Launch the game from the LiveArea.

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
  <img src="assets/screenshots/2026-11-30-231746-480723.png" alt="Pizza Tower '19 Plus Vita - Pizzascape Entrance and HUD" width="48%">
  <img src="assets/screenshots/2026-11-30-231811-118315.png" alt="Pizza Tower '19 Plus Vita - Pizzascape Gameplay and Combo" width="48%">
</p>

<p align="center">
  <img src="assets/screenshots/2026-11-30-231624-315482.png" alt="Pizza Tower '19 Plus Vita - Pause Menu" width="48%">
  <img src="assets/screenshots/2026-11-30-231552-333458.png" alt="Pizza Tower '19 Plus Vita - Options Menu" width="48%">
</p>

<sub>Captures recorded on real hardware (PS Vita PCH-1001)</sub>


---

## Controls

Pizza Tower '19 Plus uses Juju Adams' Input framework and automatically boots with the PlayStation Vita recognized as a native PlayStation gamepad (`ps4` layout). Bindings can also be customized inside the in-game Options menu.

<div align="center">

| PS Vita Input | Glyph | Input Binding | Action |
| :--- | :---: | :--- | :--- |
| **D-Pad** | <img src="assets/ps4_glyphs/dpad.png" height="24" alt="D-Pad"> | Directional (`dpad up/down/left/right`) | Move Peppino, duck/groundpound (**Down**), enter doors and portals (**Up**), charge Super Jump (**Up** while running), navigate menus |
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


## Technical Overview

The port runs the original GameMaker bytecode through a specialized C/C++ implementation of Butterscotch for PlayStation Vita. It does not emulate Windows or execute the original PC binary.

The runtime combines a GameMaker virtual machine with native fast paths, a vitaGL Modern-GL renderer and a custom audio backend. The objective is to preserve the original gameplay and visual identity while reducing CPU, GPU and memory overhead.

<div align="center">

| Component | Implementation |
| :---: | :---: |
| Game engine | GameMaker bytecode (WAD17) |
| Runtime | Customized Butterscotch |
| Graphics | vitaGL and Modern-GL |
| Textures | BC3 (DXT5) and RGBA4444 |
| Audio | OpenAL with native FMOD event support |
| Input | Native PlayStation gamepad profile |
| Data storage | BPAK archives |
</div>

## Technical Changes and Optimizations

**GameMaker runtime**

- Extended support for modern GML bytecode, structs, methods and dynamic string formatting.
- Corrected stack handling and arithmetic result types used by complex menus and game scripts.
- Added bounds checks for tilemap operations and safer handling of save data.
- Improved localization placeholder substitution for gameplay counters and option labels.

**Graphics and memory management**

- Prepared texture pages using hardware BC3 compression for large sprite sheets and RGBA4444 for selected UI and tile textures.
- A resident texture budget of 180 MiB reduces repeated texture uploads and evictions during gameplay.
- Camera-frustum culling skips off-screen sprites and tiles, reducing draw submissions.
- Small HUD surfaces can be replayed directly into the framebuffer using scissor clipping, reducing framebuffer switches.
- Adapted palette swapping, premultiplied alpha, outlines, color flashes, masks and other shaders for the Vita GPU.
- Palette remapping compensates for BC3 interpolation around color-keyed sprite edges.

**CPU and input**

- Native C fast paths for frequently executed collision, slope and enemy movement routines reduce GameMaker VM overhead.
- Accelerated input polling, gamepad detection and input state updates.
- Automatic PlayStation gamepad recognition at startup, with native button glyphs and customizable bindings.
- Native frame pacing and configurable frame rate options.

**Audio**

- Custom FMOD Studio compatibility layer maps the original game's audio events to OpenAL.
- Compressed OGG music is streamed while short WAV sound effects are cached.
- Volume and playback state are synchronized with game options and pause behavior.

**PlayStation Vita integration**

- Custom animated scooter loading screen with progress information while game data is parsed on a background thread.
- Dedicated Title ID `PT19PLUS1`, keeping the installation separate from other Pizza Tower ports.
- Custom LiveArea artwork, digital manual and trophy integration.
- Optional Brazilian Portuguese translation with language selection when the corresponding archive is installed.

**Recommended clock:** CPU 444 MHz / GPU 222 MHz. Performance ranges from 50 to 60 FPS depending on the amount of action on screen, according to project testing.

## Runtime Architecture

```text
GameMaker data and prepared assets
                 |
          BPAK archives
                 |
       Butterscotch Vita runtime
                 |
   GameMaker VM and native C fast paths
                 |
    vitaGL rendering and OpenAL audio
                 |
          PlayStation Vita
```

---

## Data Structure

```text
ux0:data/pt19plus/
    pt19plus_data.pak
    pt19plus_tex.pak
    pt19plus_ptbr.pak
```

| Archive | Contents |
| :--- | :--- |
| `pt19plus_data.pak` | GameMaker data, audio and runtime resources |
| `pt19plus_tex.pak` | Vita-prepared compressed textures |
| `pt19plus_ptbr.pak` | Optional Brazilian Portuguese translation |

Game data is distributed separately from the source tree. The existing port VPK also contains packaging resources such as LiveArea graphics, the manual and a small runtime patch archive.

## Building from Source

The repository includes the Vita application source, modified Butterscotch and vitaGL source, CMake configuration and build scripts. The dependency snapshots retain their upstream license notices.

**Requirements**

- Git, Python 3 and Docker
- The published port VPK for packaging resources
- The prepared game data for running the resulting application on Vita

Clone the repository and extract the packaging resources from a downloaded release VPK:

```bash
git clone https://github.com/WolffsRoom/PizzaTowerSage2019Mod2024Vita.git
cd PizzaTowerSage2019Mod2024Vita
python3 scripts/prepare-packaging.py /path/to/downloaded-port.vpk
```

**Linux or macOS**

```bash
docker run --rm -v "$PWD:/project" -w /project atamanenko/vitasdk-softfp:latest bash scripts/build-vita.sh
```

**Windows PowerShell**

```powershell
docker run --rm -v "${PWD}:/project" -w /project atamanenko/vitasdk-softfp:latest bash scripts/build-vita.sh
```

The resulting VPK is generated at `build/PizzaTower19Plus.vpk`. The build compiles vitaGL from source before compiling and packaging the Vita application. The existing release VPK supplies packaging resources only, not the executable.

For more information on build options and dependency sources, see [BUILDING.md](BUILDING.md) and [third-party source notes](third_party/README.md).

## Credits

- [PTPTeam Jr](https://pizza-tower-19-plus.itch.io/pizza-tower-19-plus-sage-2024-demo) for Pizza Tower '19 Plus: SAGE Demo
- [Tour De Pizza](https://twitter.com/PizzaTowerGame) for the original Pizza Tower
- [SAGE](https://sonicfangameshq.com/SAGE/) for the showcase
- [Juju Adams and Alynne Keith](https://github.com/offalynne/Input) for Input
- [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch) and its contributors for the GameMaker runner
- [Rinnegatamante](https://github.com/Rinnegatamante/vitaGL) for vitaGL
- [VitaSDK](https://vitasdk.org/) and the Vita homebrew community
- [UndertaleModTool](https://github.com/UnderminersTeam/UndertaleModTool) for game data analysis
- [MrPumpkin_P](https://gamebanana.com/mods/541036) for the Brazilian Portuguese translation
- Wolff's Room for the PS Vita port

## Legal Notice

The bundled Butterscotch and vitaGL source retains its original license notices. See [third-party source notes](third_party/README.md) for details.

This is an unofficial, non-commercial fan port. All original game assets and characters belong to their respective owners. The project is not affiliated with or endorsed by Tour De Pizza or PTPTeam Jr.

---

<div align="center">
  <a href="https://wolffsroom.github.io/WolffsRoomSite/">
    <img src="https://github.com/user-attachments/assets/57c4ecdc-c759-41d9-9105-6c10487aad6b" alt="Wolff's Room" width="140">
  </a>
  <p>Also available on Wolff's Store for PlayStation Vita.</p>
</div>
