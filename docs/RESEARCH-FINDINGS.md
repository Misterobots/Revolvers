# Switch 2 / UE5 / NVN2 Static Recompilation — Research Findings & Engineering Notes

This document records systemic runtime findings discovered while stabilizing **Orbitals** (Unreal Engine 5 on Switch 2 / NVN2 ABI 231.40) for long play sessions, full PC settings parity, and universal RecompLauncher / desktop launcher support. None of these notes contain game code or assets; they are architectural invariants intended to help future Switch 2 / UE5 / NVN2 recompilation efforts avoid recurring failure modes.

---

## 1. Long-Session Stability (Vulkan / NVN2 / Kernel)

Long play sessions (30+ minutes, multiple level transitions, menu swaps, and split-screen play) expose compounding resource-lifecycle bugs that never appear in short boot tests:

1. **Transient Render Target Aliasing & Storage Reuse (`vk_texture.c`, `vk_gpa.c`, `vk_memory.c`)**
   - UE5's RDG (Render Dependency Graph) aggressively recycles GPU virtual/physical pool memory across frames for textures of different formats, dimensions, and layouts.
   - **Invariant:** Whenever a newly registered or written texture aliases an existing GPA range, stale image views, descriptor slots, and storage-rewritten states must be retired/invalidated deterministically so later passes never sample stale aliased contents or trigger Vulkan layout/validation hazards.
2. **Driver Sampler Allocation Caps (`maxSamplerAllocationCount`) (`vk_texture.c`)**
   - Desktop NVIDIA drivers enforce a hard limit of `4000` live `VkSampler` objects per `VkDevice`. Floating-point LOD parameters (`lod_min`, `lod_max`, `lod_bias`, `aniso`) and unused border colors can slowly fragment the sampler hash map over long sessions until `vkCreateSampler` fails.
   - **Invariant:** Canonicalize and quantize sampler key floats (`q_samp_float`), zero border color bytes whenever no wrap axis uses `CLAMP_TO_BORDER`, guard against `maxSamplerAllocationCount`, and apply live overrides (such as `NX2NAVI_ANISO`) directly onto the cache key while bumping `samp_gen++` so samplers are safely reused across live setting changes without leaking.
3. **Pipeline, Sync, & Memory Pool Teardown (`vk_pipeline.c`, `vk_sync.c`, `vk_headroom.c`, `kernel.c`)**
   - Unbounded caches, leaked kernel/IPC handles, or uncollected deferred-destroy queues eventually exhaust VRAM headroom or kernel handle slots (4096 handles).
   - **Invariant:** Bound descriptor/pipeline/memory growth, track VRAM pressure/headroom continuously, and ensure audio/service retries (e.g. Wwise `OpenOutputStream`) never leak kernel session handles.
4. **Audio Clock Decoupling for Wwise (`audio_mixer.c`)**
   - UE5/Wwise games write to `nn::audio::OpenOutputStream` and synchronize game/load threads against its free-frame count and `SystemEvent`.
   - If the host audio sink drains slowly (e.g., an inactive HDMI display or Bluetooth renegotiation), device-paced free counts stall the entire game.
   - **Invariant:** Pace free-frame accounting on a monotonic host clock (`NX2NAVI_AUDIO_CLOCK=1`) with a 5 ms wakeup timer, dropping only excessive host queue lag (>4x buffer) rather than stalling the guest.

---

## 2. Switch 2 NVN2 & In-Game Settings Pitfalls

1. **NVN2 Window ColorSpace & HDR Metadata Procs (`nvn_procs.inc`, `nvn_api_obj.c`)**
   - UE5 on Switch 2 resolves 10 NVN2 window procs (`nvnWindowBuilder[Set/Get]ColorSpace`, `nvnWindow[Builder][Set/Get]HdrDisplayMetadata`, `nvnWindow[Builder][Set/Get]HdrContentMetadata`).
   - Leaving these as `nvn_trap` returning `0` leaves guest output structs uninitialized or triggers fatal traps when toggling HDR/display modes in-game.
   - **ABI Tip:** `NVNwindowBuilder` (64 B) and `NVNwindow` (384 B) have strict `FITS(...)` size constraints. Store extended NVN2 metadata and >4 swapchain texture pointers in a small host-side side table keyed by object pointer (`win_ext_t`) rather than growing the guest-resident structs.
2. **Swapchain Re-initialization & Active Texture Counts (`nvn_api_obj.c`)**
   - UE5 recreates its NVN queue/window across menu transitions and may request >4 swapchain textures or adjust active texture count on VSync changes.
   - Supporting up to `8` swapchain textures (`WIN_MAX_TEX = 8`) and clamping `nvnWindowSetNumActiveTextures` avoids UE5 RHI `check()` aborts.
3. **Co-op `nn::hid` Traps & Player 2 Rumble (`ov_input.c`, `input.c`)**
   - `GetVibrationDeviceHandles`: UE5 can query with a multi-bit `NpadStyleSet` mask; aborting on `__builtin_popcount(style) != 1` crashes controller settings. Iterate the SDK priority table instead.
   - `DisconnectNpad`: In-game controller reassignment can invoke `DisconnectNpad` on Player 1; clearing host `allowed` permanently kills P1 input. Keep the virtual host pad active.
   - **Player 2 Vibration (`0x103`):** Switch vibration handles encode `style_index` in byte 0, `npad_id` in byte 1, and motor side (`0` left / `1` right) in byte 2. Handle `0x103` is Player 2 (`id = 1`, `FullKey = 3`, left motor). Routing both `pad_id()` (P1) and `id == 1` (P2) to per-player SDL rumble fixes co-op vibration.
4. **Multi-Stream Wwise Gain & Unfocused Muting (`audio_mixer.c`)**
   - Tracking `cfg_version()` in a single `static unsigned seen` across all `HostStream` slots means only the first stream that writes after a volume change updates its gain. Store `cfg_seen` and `last_muted` per `HostStream`.
   - Implement **Mute When Unfocused** (`NX2NAVI_MUTE_UNFOCUSED`) by zeroing SDL stream gain while keeping the stream and its clock running so Wwise never deadlocks on Alt-Tab.

---

## 3. Universal PC Settings, Benchmark Mode, & Launcher Architecture

To make the PC experience consistent across Switch / Switch 2 recomps (Orbitals, Rekarina/Ocarina, and future titles):

1. **Engine-Native UE5 Graphics Settings Without Binary Patches (`ue_settings.c`, `romfs.c`)**
   - UE5 reads `UECommandLine.txt` from RomFS once at boot. Overlaying `UECommandLine.txt` in `romfs.c` with a structured composer (`ue_settings.c`) turns clean INI keys (`ue_res`, `ue_scale`, `ue_quality`, `ue_aa`, `ue_shadows`, `ue_postprocess`, `ue_effects`, `ue_view_dist`, `ue_motion_blur`, `ue_dof`, `ue_bloom`) into standard `-ResX/-ResY` and `-dpcvars=...` arguments while preserving manual `NX2NAVI_UE_ARGS`.
2. **Live PC Backends Over Upstream Title-Specific Hacks**
   - **Stick Sensitivity:** Replace title-specific asset patching (e.g., TotK `PlayerCamera.pack.zs`) with live right-stick X/Y sensitivity and axis inversion directly in `input.c` for both P1 and P2.
   - **Menu UI Audio:** When a title's RomFS lacks Nintendo `.bwav` UI sounds (and uses Wwise instead of `audren`), synthesize lightweight 48 kHz procedural UI tones in `menu_sound.c` on a dedicated SDL stream so `MENU_SOUND_VOLUME` works universally.
   - **Live Display & Audio Switching:** Enumerate Win32 monitors (`EnumDisplayMonitors`) for instant window/fullscreen relocation (`NX2NAVI_MONITOR`), enumerate SDL3 playback devices (`SDL_GetAudioPlaybackDevices`) for live audio output switching (`NX2NAVI_AUDIO_DEVICE`), and enable live `vk_color.c` SDR calibration and `vk_hdr.c` HDR10.
3. **In-Game Benchmark Mode (`menu.cpp` -> `benchmark-report.json`)**
   - Triggered either from the PC menu's **System** tab or via `NX2NAVI_BENCHMARK=1` from the launcher.
   - Records per-frame deltas during active gameplay (pausing while the overlay menu is open), computes **Avg FPS**, **1% Low**, **0.1% Low**, **Avg ms**, and **Max ms**, displays a live HUD banner, and writes `benchmark-report.json` for launcher-side tuning recommendations.
4. **Universal Launcher & Hardware Auto-Tuning (`launcher/game_cfg.py`, `launcher/ui/app.py`, `recomplauncher.json`)**
   - **Manifest-First Discovery:** Read `recomplauncher.json` (`start.program`, `start.args`, `start.env`, `name`) with fallback executable detection so the launcher is never hardcoded to one title.
   - **Exact 64-bit VRAM Detection on Windows:** `Win32_VideoController.AdapterRAM` is a 32-bit `uint32` capped at 4 GB. Reading `HardwareInformation.qwMemorySize` from `HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\000*` returns exact 64-bit VRAM (e.g., 16 GB / 24 GB) instantaneously with zero subprocess overhead.
   - **Shader Cache Verification:** Validate `shader-cache/`, `shader-prepared.bin`, `pipeline-cache.bin`, and `nx2navi_xlate.id` (accepting both 64-char SHA-256 hashes and translator tags), offering one-click stale pipeline cache cleanup without discarding translated SPIR-V shaders.
