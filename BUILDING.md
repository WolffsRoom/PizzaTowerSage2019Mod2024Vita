# Building the PS Vita port

## Repository layout

```text
src/                         Vita application and CMake project
src/source/                  Startup, input, rendering and trophy integration
third_party/butterscotch/     Modified GameMaker runtime and vendor sources
third_party/vitaGL/           Modified graphics library
scripts/                     Build and packaging utilities
assets/                      Public project artwork and screenshots
packaging/                   Local resources extracted from a release VPK
build/                       Generated executable and VPK
```

## Prerequisites

Install Git, Python 3 and Docker with Linux containers enabled. Download an official port VPK from GitHub Releases. The source tree does not include game data, SDK binaries or the VPK packaging resources.

Prepare the resources from the downloaded VPK:

```bash
python3 scripts/prepare-packaging.py /path/to/downloaded-port.vpk
```

This extracts only the manual, artwork, trophy package, loading resources and runtime patch archive. It does not reuse the original executable.

Build with Docker from the repository root:

```bash
docker run --rm -v "$PWD:/project" -w /project atamanenko/vitasdk-softfp:latest bash scripts/build-vita.sh
```

On Windows PowerShell, use:

```powershell
docker run --rm -v "${PWD}:/project" -w /project atamanenko/vitasdk-softfp:latest bash scripts/build-vita.sh
```

The tested container image digest is `sha256:16c2bd8452aaa58d4c423febc73fcc273e41bbc6282a7c0de495d962903f34e7`. Use the digest in place of the tag to pin the toolchain.

The script builds vitaGL with softfp ABI, no splash screen and no debug checks. It then cross-compiles the port with VitaSDK and packages `build/PizzaTower19Plus.vpk`.

For a native Linux build, install a compatible softfp VitaSDK and the required libraries (vitaGL dependencies, vitashark, SceShaccCgExt, taiHEN, kubridge, OpenAL, mathneon and zlib). Set VITASDK and ensure its tools are on PATH before running `bash scripts/build-vita.sh`.

## Build options

| Environment variable | Purpose |
| :--- | :--- |
| JOBS | Parallel compilation jobs |
| PORT_VERSION | Vita APP_VER metadata in NN.NN format |
| PORT_BUILD_LABEL | Runtime build label |

For a fresh build, remove only generated build output and vitaGL object files in your local checkout, or use a fresh checkout.

## Game data

The compiled VPK still requires the prepared data archives in `ux0:data/pt19plus/`. Download the separate data ZIP from the release and extract it to `ux0:data/`.

The optional `scripts/pack-pt19plus-pak.py` utility packs already prepared assets from a local `data-vita/` directory. It does not convert the original PC game into Vita-ready textures or audio by itself.

## Testing

Install your generated VPK using VitaShell. Verify startup, controls, menus, audio, level transitions and save handling on hardware. The runtime log is available at `ux0:data/pt19plus/pt19plus.log`.

The dependency base revisions and license notices are documented in [third_party/README.md](third_party/README.md).
