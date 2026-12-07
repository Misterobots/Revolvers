# Revolvers

A clean, **build-from-dump** Windows installer and build kit for running **Orbitals** natively on PC using your own legally dumped Switch 2 copy.

> **Disclaimer:** This repository and its releases contain **zero** copyrighted game code, game assets, binaries, or shader caches. You **must** supply your own original Switch 2 copy of *Orbitals* (in `.nup` or extracted `exefs/` + `romfs/` folder format) during installation.

---

## Quick Start (Recommended)

1. Download **`Orbitals-Builder-Setup.exe`** from the [Releases](../../releases) page.
2. Run **`Orbitals-Builder-Setup.exe`** and choose your install directory (defaults to `C:\Games\Orbitals`).
3. Select your Switch 2 dump:
   - **`.NUP` file** *(recommended)*, or
   - **Extracted game folder** containing `exefs/` and `romfs/`.
4. Wait ~2–5 minutes while the installer verifies the game ID, lifts and compiles `orbitals.exe`, extracts `romfs`, and creates Start Menu / Desktop shortcuts.

### In-Game Menu & Controls
- **Open Menu:** `Esc` or `F1` on keyboard, or **Guide/Home** / **`Back+Start` (`Minus+Plus`)** on any connected controller.
- **Screen tab:** Borderless Fullscreen / Windowed, live multi-monitor selector, Window Resolution (16:9 / 16:10 / 21:9 / 32:9), Presentation / VSync (`Mailbox` / `FIFO` / `Immediate`), FPS Limit (`30`–`240` / `Monitor Rate` / `Unlimited`), UE5 Render Resolution / 3D Scale / Scalability / Motion Blur / DoF / Bloom, AMD FSR 1 & Sharpness, live Anisotropic Filtering (`2x`–`16x`), HDR10 + Nits, and live SDR Color Calibration.
- **Game & Sound tabs:** Live Split-screen Side Swap (Maki / Omura), Game Language, Docked / Handheld mode, Master Volume, live Audio Output Device switching, Mute When Unfocused, Speaker Channels, and Menu UI Sounds.
- **Controls tab:** Assign Player 1 and Player 2 independently (`Auto`, `Gamepad 1`, `Gamepad 2`, `Keyboard`, or `Off` for P2), P1 + P2 vibration & impulse triggers, live Right-Stick & Mouse X/Y sensitivity and inversion, Trigger Deadzone, Walk Key, and full Key/Mouse/Gamepad remapping.
- **System tab:** Menu Language, Discord Rich Presence, **30s Benchmark Mode** (Avg / 1% Low / 0.1% Low FPS -> `benchmark-report.json`), Diagnostic Report (`F8`), and Reset All Settings.
- **Universal Launcher & Research Notes:** The bundled launcher includes Shader Cache Verification, Hardware Auto-Performance Tuning, Game Settings, and Benchmark Mode. See [docs/RESEARCH-FINDINGS.md](docs/RESEARCH-FINDINGS.md) for Switch 2 / UE5 / NVN2 engineering findings.
- **Saves & Settings:** Stored locally in `profile/` and `nx2navi.ini` inside your install folder (preserved automatically on reinstall or uninstall).

---

## System Requirements

- **OS:** Windows 10 / 11 (64-bit)
- **GPU:** Vulkan-capable GPU with current drivers (NVIDIA / AMD / Intel)
- **Disk Space:** ~15 GB free during build (~11 GB after temporary build cache is cleaned up)
- **Build Prerequisites (auto-installed if missing during setup):**
  - Python 3 (`numpy`, `lz4`, `zstandard`, `zbic`)
  - MSYS2 UCRT64 (`clang`, `gcc`, `sdl3`, `opus`, `libvpx`, `dav1d`, `zstd`, `vulkan-headers`, `vulkan-loader`, `vulkan-memory-allocator`)
  - .NET 10 Runtime (for shader translation of new shaders)

---

## Building the Installer From Source

1. Install [Inno Setup 6](https://jrsoftware.org/isinfo.php).
2. Compile `orbitals-builder.iss`:
   ```powershell
   & "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" orbitals-builder.iss
   ```
3. The compiled installer is written to `dist\Orbitals-Builder-Setup.exe`.

---

## RecompLauncher

Revolvers ships a `stage/recomplauncher.json` manifest for [RecompLauncher](https://recomplauncher.com/sdk). The player picks their own Orbitals Digital Deluxe `.nup`; the launcher's one-time setup (`kit/tools/recomplauncher_prepare.py`) builds the game from it, the same as the installer, and then prepares the shaders so the first play does not stop to translate them.

**Shader preparation.** Orbitals keeps its shaders in its Unreal Engine 5 IoStore container, Oodle-compressed. `kit/tools/ue_shaders.py` reads them from the player's own files, using the game's own decoder through `orbitals.exe --oodle-serve` (`kit/tools/oodle_find.py` locates it in `main`). It joins them with the shader list in `kit/tools/data/orbitals/`, which holds code hashes, bind states and pipeline states recorded in play and no game code. Then it runs `--prepare-shaders` and `--prewarm`, which build every recorded shader and pipeline into the caches.

**Updating the shader list** from a build that has been played further (do this before a release):

```powershell
python stage\kit\tools\ue_shaders.py <build> --strip stage\kit\tools\data\orbitals\shader-inputs.bin
copy <build>\shader-answers.bin stage\kit\tools\data\orbitals\
copy <build>\pipeline-keys.bin stage\kit\tools\data\orbitals\
```

**Release zip** (`Orbitals-v<version>-Windows-x64.zip`): `recomplauncher.json` and `nx2navi.ini` at the top, `sidecars/` (copied beside `orbitals.exe` during `recomplauncher_prepare.py` so no launcher mistakes a sidecar `.exe` for the game), and `kit/` without `*.bak*` files. Never include game files. Setup runs with the translator settings in the manifest's `prepare.env`, which must match `start.env`, because the shader cache is keyed by them.

### Automated Releases

Merging any PR to `main` that bumps `MyAppVersion` in `orbitals-builder.iss` (or pushing a `v*` tag directly) triggers [.github/workflows/release.yml](.github/workflows/release.yml) on `windows-latest`, which automatically creates the `v<version>` tag if it does not exist, compiles `Orbitals-Builder-Setup.exe`, packages `Orbitals-v<version>-Windows-x64.zip`, generates `SHA256SUMS.txt`, and publishes the GitHub Release with auto-generated notes. You can also run it manually from the **Actions** tab.
## License & Notices

See [LICENSE](LICENSE), [LICENSE-ADDITIONS](LICENSE-ADDITIONS), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
