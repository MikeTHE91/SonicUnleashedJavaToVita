# Sonic Unleashed — PS Vita Port

Native PlayStation Vita port of **Sonic Unleashed (J2ME v1.29)** built in C++17 with VitaSDK (`vita2d`, `SceCtrl`, `SceTouch`, `SceAudio`), bundling the original `Sonic-Unleashed_J2ME_EN_v129.jar`, custom LiveArea bubble/background/startup icons, embedded General MIDI audio synthesis, persistent RMS saves, and automated GitHub Actions `.vpk` builds.

## Features
- **100% Authentic Gameplay**: Runs `Sonic-Unleashed_J2ME_EN_v129.jar` natively via a self-contained C++17 CLDC/MIDP 2.0 virtual machine — all Daytime Sonic & Nighttime Werehog stages, bosses, cutscenes, and Time Attack mode.
- **PS Vita LiveArea Assets**: Custom 8-bit indexed PNG `icon0.png` (128×128), `bg.png` (840×500), `startup.png` (280×158), `pic0.png` (960×544), `template.xml`, and Title ID `SOUN00129`.
- **Hardware-Accelerated Display**: Centered 176×220 rendering on the 960×544 screen with a themed Day/Night bezel and on-screen controls legend. Press **SELECT** for display scaling (Aspect Fit / 2× Pixel Sharp / Full Widescreen), Nearest/Bilinear filtering, control presets, and volume.
- **Embedded MIDI Synthesizer**: Polyphonic 44.1 kHz stereo General MIDI music & SFX via `SceAudio` with zero external SoundFont setup required.
- **Persistent Saves**: MIDP `RecordStore` saves automatically to `ux0:data/SOUN00129/`.

## PS Vita Controls
| PS Vita Input | Action |
|---|---|
| **D-Pad / Left Stick** | Move / Menu Navigation / Jump (Up) / Crouch (Down) |
| **Cross (✕)** | OK / Sonic Boost / Werehog Attack *(swappable with ○ in SELECT menu)* |
| **Circle (○)** | Jump *(swappable with ✕ in SELECT menu)* |
| **Square (□)** | Spin Ball / Crouch |
| **Triangle (△) / L** | Left Softkey (Yes / Select / Confirm) |
| **R / START** | Right Softkey (No / Pause / Back) |
| **SELECT** | Open PS Vita Options Menu |
| **Front Touch (Bottom L/R)** | Tap Left / Right Softkey |

## Installation on PS Vita
1. Download `SonicUnleashedVita.vpk` from the **GitHub Actions** artifacts (or Releases).
2. Transfer `SonicUnleashedVita.vpk` to your PS Vita (`ux0:`) via VitaShell (USB or FTP).
3. Select the `.vpk` in VitaShell and press **✕** to install.
4. Launch **Sonic Unleashed** from the LiveArea!

## Building Locally
### PS Vita VPK (requires VitaSDK)
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
# Output: build/SonicUnleashedVita.vpk
```

### Linux Host Smoke Test
```bash
cmake -B build-headless -DBUILD_HEADLESS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-headless -j$(nproc)
./build-headless/sonic_headless
```