# Sonic Unleashed — PS Vita Port

Native PlayStation Vita port of **Sonic Unleashed (J2ME v1.29)** built in C++17 with VitaSDK (`vita2d`, `SceCtrl`, `SceTouch`, `SceAudio`), bundling the original `Sonic-Unleashed_J2ME_EN_v129.jar`, custom LiveArea bubble/background/startup icons, an optimized inline-cached J2ME VM, a compact 32-voice General MIDI wavetable synthesizer, persistent saves & settings, and automated GitHub Actions `.vpk` builds + Releases.

## Features & Enhancements
- **Optimized C++17 J2ME Runtime**: Constant-pool inline caching for fields/methods, monomorphic virtual-call caching, O(1) direct-indexed heap table, zero-allocation stack frames, and ARM Cortex-A9 NEON `-O3` optimization for smooth, drop-free performance.
- **Fullscreen 960×544 + Sharp Scaling Modes**: Boots in **Fullscreen 960×544** by default, with 4 switchable modes in the `SELECT` menu (**Fullscreen 960×544**, **Aspect Fit 435×544** with Day/Night bezel, **2× Integer Sharp 352×440**, and **Wide Zoom Fill 960×544**), Nearest/Bilinear filtering, and optional **LCD / CRT Scanlines**.
- **Compact Banked General MIDI Synth**: 32-voice polyphonic wavetable + ADSR + low-pass filter + drum kit synthesizer in ~32 KB RAM (zero `.sf2` bloat), keeping `SceAudio` ultra-responsive.
- **Game Speed Modes & FPS HUD**: Switch between **1.0× Original**, **1.35× Smooth**, and **1.75× Turbo** game speeds, toggle the live **FPS Counter**, and save all preferences persistently to `ux0:data/SOUN00129/settings.cfg`.
- **PS Vita LiveArea Assets**: Custom 8-bit indexed PNG `icon0.png` (128×128), `bg.png` (840×500), `startup.png` (280×158), `pic0.png` (960×544), `template.xml`, and Title ID `SOUN00129`.
- **Persistent Saves**: MIDP `RecordStore` saves automatically to `ux0:data/SOUN00129/`.

## PS Vita Controls
| PS Vita Input | Action |
|---|---|
| **D-Pad / Left Stick** | Move / Menu Navigation / Jump (Up) / Crouch (Down) |
| **Right Stick (Diagonals)** | Quick Jump Left (`1`), Jump Right (`3`), Sonic Ball Left (`7`), Sonic Ball Right (`9`) |
| **Cross (✕)** | Jump *(swappable with ○ in SELECT menu)* |
| **Circle (○)** | OK / Sonic Boost / Werehog Attack *(swappable with ✕ in SELECT menu)* |
| **Square (□)** | Spin Ball / Crouch |
| **Triangle (△) / L** | Left Softkey (Yes / Select / Confirm) |
| **R / START** | Right Softkey (No / Pause / Back) |
| **SELECT / Top-Right Touch** | Open PS Vita Options Menu |
| **Front Touch (Bottom L/R)** | Tap Left / Right Softkey |

## Installation on PS Vita
1. Download `SonicUnleashedVita.vpk` from the **Releases** page (or GitHub Actions artifacts).
2. Transfer `SonicUnleashedVita.vpk` to your PS Vita (`ux0:`) via VitaShell (USB or FTP).
3. Select `SonicUnleashedVita.vpk` in VitaShell and press **✕** to install.
4. Launch **Sonic Unleashed** from the LiveArea!

## Building Locally
### PS Vita VPK (requires VitaSDK)
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
# Output: build/SonicUnleashedVita.vpk
```

### Linux Host Verification
```bash
cmake -B build-headless -DBUILD_HEADLESS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-headless -j$(nproc)
./build-headless/sonic_headless
```