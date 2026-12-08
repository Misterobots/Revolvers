"""Universal recomp launcher helpers: game discovery, nx2navi.ini editing, shader cache verification,
hardware detection & auto-performance tuning, and benchmark mode orchestration.

Designed to stay game-agnostic so the same UX works across Orbitals, Rekarina/Ocarina, and other
NX2navi / RecompLauncher builds.
"""
from __future__ import annotations

import ctypes
import json
import os
import re
import subprocess
import sys
from pathlib import Path


# ---- Universal game discovery (recomplauncher.json or fallback exe scan)

def load_manifest(game_dir: str | Path) -> dict:
    p = Path(game_dir) / 'recomplauncher.json'
    if not p.is_file():
        return {}
    try:
        return json.loads(p.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def game_title(game_dir: str | Path) -> str:
    m = load_manifest(game_dir)
    if m.get('name'):
        return str(m['name'])
    gd = Path(game_dir)
    if (gd / 'orbitals.exe').is_file():
        return 'Orbitals'
    if (gd / 'ocarina.exe').is_file():
        return 'Ocarina of Time'
    return gd.name or 'NX2navi Game'


def find_game_exe(game_dir: str | Path) -> tuple[Path | None, list[str], dict[str, str]]:
    """Return (exe_path, args, env_overrides) for launching any recomp in game_dir."""
    gd = Path(game_dir)
    m = load_manifest(gd)
    start = m.get('start') or {}
    env = {str(k): str(v) for k, v in (start.get('env') or {}).items()}
    raw_args = [str(a).replace('{install}', str(gd)) for a in (start.get('args') or [])]
    prog = start.get('program') or []
    if prog:
        cand = gd / prog[0]
        if cand.is_file():
            return cand, raw_args, env
    for name in ('orbitals.exe', 'ocarina.exe', 'nx2navi.exe'):
        cand = gd / name
        if cand.is_file():
            args = []
            if (gd / 'exefs').is_dir() and (gd / 'romfs').is_dir() and name == 'orbitals.exe':
                args = ['--exefs', str(gd / 'exefs'), '--romfs', str(gd / 'romfs')]
            return cand, args, env
    return None, [], env


# ---- Universal nx2navi.ini reader / writer (preserves comments and unknown keys)

KEY_SECTIONS = {
    'fullscreen': 'display', 'monitor': 'display', 'window_size': 'display', 'vk_present': 'display',
    'perf_overlay': 'display', 'upscaler': 'display', 'sharpness': 'display', 'aniso': 'display',
    'aspect': 'display', 'hdr': 'display', 'color_preset': 'display',
    'ue_res': 'display', 'ue_scale': 'display', 'ue_quality': 'display',
    'ue_aa': 'display', 'ue_shadows': 'display', 'ue_postprocess': 'display',
    'ue_effects': 'display', 'ue_view_dist': 'display', 'ue_motion_blur': 'display',
    'ue_dof': 'display', 'ue_bloom': 'display',
    'fps_limit': 'frame rate',
    'volume': 'audio', 'audio_channels': 'audio', 'audio_device': 'audio',
    'mute_unfocused': 'audio', 'menu_sound_volume': 'audio',
    'player1': 'input', 'player2': 'input', 'swap_splitscreen': 'input', 'pad_layout': 'input',
    'motion': 'input', 'rumble_strength': 'input', 'stick_sens': 'input', 'mouse_sens': 'input',
    'lang': 'language', 'menu_lang': 'language', 'operation_mode': 'language',
    'mods_order': 'mods', 'mods_disabled': 'mods',
    'assume_focus': 'display', 'discord_rpc': 'discord', 'benchmark': 'diagnostics',
}


class Nx2Ini:
    def __init__(self, path: str | Path):
        self.path = Path(path)
        self.values: dict[str, str] = {}
        self.load()

    def load(self) -> None:
        self.values.clear()
        if not self.path.is_file():
            return
        try:
            text = self.path.read_text(encoding='utf-8-sig', errors='replace')
        except OSError:
            return
        for raw in text.splitlines():
            s = raw.strip()
            if not s or s.startswith(('#', ';', '[')) or '=' not in s:
                continue
            k, v = s.split('=', 1)
            k = k.strip().lower()
            if k.startswith('nx2navi_'):
                k = k[8:]
            v = v.strip().strip('"')
            if k:
                self.values[k] = v

    def get(self, key: str, default: str = '') -> str:
        return self.values.get(key.lower(), default)

    def set(self, key: str, value: str) -> None:
        k = key.lower()
        if value == '':
            self.values.pop(k, None)
        else:
            self.values[k] = str(value)

    def save(self, changed: dict[str, str] | None = None) -> None:
        if changed:
            for k, v in changed.items():
                self.set(k, v)
        lines: list[str] = []
        if self.path.is_file():
            try:
                lines = self.path.read_text(encoding='utf-8-sig', errors='replace').splitlines()
            except OSError:
                lines = []

        # Update existing keys in place
        remaining = dict(self.values)
        out: list[str] = []
        for raw in lines:
            s = raw.strip()
            if s and not s.startswith(('#', ';', '[')) and '=' in s:
                k = s.split('=', 1)[0].strip().lower()
                if k.startswith('nx2navi_'):
                    k = k[8:]
                if k in remaining:
                    out.append(f'{k} = {remaining.pop(k)}')
                    continue
                if changed and k in {c.lower() for c in changed} and k not in self.values:
                    continue
            out.append(raw)

        # Append new keys grouped by section
        by_sec: dict[str, list[tuple[str, str]]] = {}
        for k, v in remaining.items():
            sec = KEY_SECTIONS.get(k, 'display')
            by_sec.setdefault(sec, []).append((k, v))
        for sec, items in by_sec.items():
            header = f'[{sec}]'
            idx = next((i for i, ln in enumerate(out) if ln.strip().lower() == header.lower()), -1)
            if idx >= 0:
                ins = idx + 1
                while ins < len(out) and not out[ins].strip().startswith('['):
                    ins += 1
                for k, v in items:
                    out.insert(ins, f'{k} = {v}')
                    ins += 1
            else:
                if out and out[-1].strip():
                    out.append('')
                out.append(header)
                for k, v in items:
                    out.append(f'{k} = {v}')

        self.path.write_text('\n'.join(out) + '\n', encoding='utf-8')


# ---- Shader cache checking & verification

def check_shaders(game_dir: str | Path) -> dict:
    """Inspect shader cache health in game_dir. Returns a status dict."""
    gd = Path(game_dir)
    sc_dir = gd / 'shader-cache'
    cache_files = 0
    if sc_dir.is_dir():
        try:
            with os.scandir(sc_dir) as it:
                for _ in it:
                    cache_files += 1
        except OSError:
            pass
    prepared = gd / 'shader-prepared.bin'
    answers = gd / 'shader-answers.bin'
    pipe_cache = gd / 'pipeline-cache.bin'
    xlate_id_file = gd / 'nx2navi_xlate.id'
    xlate_id = xlate_id_file.read_text(encoding='utf-8', errors='replace').strip() if xlate_id_file.is_file() else ''

    manifest = load_manifest(gd)
    expected_id = (manifest.get('start') or {}).get('env', {}).get('NX2NAVI_XLATE_ID', '')

    # nx2navi_xlate.id may be a 64-char SHA-256 hash of the translator binary/env rather than the short tag.
    is_sha256 = bool(re.fullmatch(r'[0-9a-fA-F]{64}', xlate_id))
    stale = bool(expected_id and xlate_id and not is_sha256 and expected_id != xlate_id)
    ready = (prepared.is_file() or cache_files > 0) and not stale
    if stale:
        summary = f'Stale cache ({xlate_id} != {expected_id})'
        style = 'salmon'
    elif ready:
        pc_mb = pipe_cache.stat().st_size / (1024 * 1024) if pipe_cache.is_file() else 0.0
        summary = f'Ready ({cache_files:,} shaders, {pc_mb:.1f} MB pipeline cache)'
        style = 'normal'
    elif cache_files > 0:
        summary = f'Partial ({cache_files:,} cached; run Shader Check)'
        style = 'dim'
    else:
        summary = 'Not prepared (will compile on first play)'
        style = 'salmon'

    return {
        'ready': ready,
        'stale': stale,
        'cache_files': cache_files,
        'has_prepared': prepared.is_file(),
        'has_pipeline_cache': pipe_cache.is_file(),
        'xlate_id': xlate_id,
        'expected_id': expected_id,
        'summary': summary,
        'style': style,
    }


def clear_pipeline_cache(game_dir: str | Path) -> int:
    """Remove only the Vulkan driver pipeline cache (keeps translated SPIR-V shaders)."""
    gd = Path(game_dir)
    removed = 0
    for name in ('pipeline-cache.bin', 'pipeline-keys.bin'):
        p = gd / name
        if p.is_file():
            try:
                p.unlink()
                removed += 1
            except OSError:
                pass
    return removed


# ---- Hardware detection & Auto Performance Settings

def detect_hardware() -> dict:
    """Detect CPU cores, RAM, primary monitor resolution/Hz, and GPU name/VRAM on Windows."""
    info = {
        'cpu_cores': os.cpu_count() or 4,
        'ram_gb': 16.0,
        'gpu_name': 'Unknown GPU',
        'vram_gb': 8.0,
        'mon_w': 1920,
        'mon_h': 1080,
        'mon_hz': 60,
    }
    if sys.platform == 'win32':
        # RAM via GlobalMemoryStatusEx
        try:
            class MEMORYSTATUSEX(ctypes.Structure):
                _fields_ = [
                    ('dwLength', ctypes.c_uint32), ('dwMemoryLoad', ctypes.c_uint32),
                    ('ullTotalPhys', ctypes.c_uint64), ('ullAvailPhys', ctypes.c_uint64),
                    ('ullTotalPageFile', ctypes.c_uint64), ('ullAvailPageFile', ctypes.c_uint64),
                    ('ullTotalVirtual', ctypes.c_uint64), ('ullAvailVirtual', ctypes.c_uint64),
                    ('ullAvailExtendedVirtual', ctypes.c_uint64),
                ]
            ms = MEMORYSTATUSEX()
            ms.dwLength = ctypes.sizeof(ms)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(ms)):
                info['ram_gb'] = round(ms.ullTotalPhys / (1024 ** 3), 1)
        except Exception:
            pass
        # Primary monitor resolution
        try:
            user32 = ctypes.windll.user32
            info['mon_w'] = int(user32.GetSystemMetrics(0)) or 1920
            info['mon_h'] = int(user32.GetSystemMetrics(1)) or 1080
        except Exception:
            pass
        # GPU name & exact 64-bit VRAM from Windows Display Class registry (fast, no subprocess, handles >4 GB VRAM)
        try:
            import winreg
            base = r'SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
            best = None
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, base) as root:
                for i in range(16):
                    try:
                        subname = winreg.EnumKey(root, i)
                    except OSError:
                        break
                    if not subname.isdigit():
                        continue
                    try:
                        with winreg.OpenKey(root, subname) as sk:
                            nm, _ = winreg.QueryValueEx(sk, 'DriverDesc')
                            nm = str(nm or '')
                            if not nm or 'Basic Display' in nm:
                                continue
                            vram_bytes = 0
                            for vkey in ('HardwareInformation.qwMemorySize', 'HardwareInformation.MemorySize'):
                                try:
                                    val, _ = winreg.QueryValueEx(sk, vkey)
                                    if isinstance(val, int) and val > 0:
                                        vram_bytes = val
                                        break
                                    if isinstance(val, bytes) and len(val) in (4, 8):
                                        vram_bytes = int.from_bytes(val, 'little')
                                        break
                                except OSError:
                                    pass
                            vram = vram_bytes / (1024 ** 3) if vram_bytes else 0.0
                            score = 3 if any(k in nm for k in ('RTX', 'RX 6', 'RX 7', 'RX 8', 'RX 9', 'Arc A', 'Arc B')) else (
                                2 if any(k in nm for k in ('GTX', 'Radeon', 'GeForce')) else 1)
                            if best is None or (score, vram) > (best[0], best[1]):
                                best = (score, vram, nm)
                    except OSError:
                        continue
            if best:
                info['gpu_name'] = best[2]
                if best[1] > 0.5:
                    info['vram_gb'] = round(best[1], 1)
        except Exception:
            pass
        # Fallback to PowerShell CIM if registry yielded no GPU name
        if info['gpu_name'] == 'Unknown GPU':
            try:
                r = subprocess.run(
                    ['powershell', '-NoProfile', '-Command',
                     'Get-CimInstance Win32_VideoController | Select-Object Name,AdapterRAM | ConvertTo-Json -Compress'],
                    capture_output=True, text=True, timeout=4, creationflags=0x08000000,
                )
                if r.returncode == 0 and r.stdout.strip():
                    data = json.loads(r.stdout.strip())
                    if isinstance(data, dict):
                        data = [data]
                    best = None
                    for d in data:
                        nm = str(d.get('Name') or '')
                        if not nm or 'Basic Display' in nm:
                            continue
                        score = 3 if any(k in nm for k in ('RTX', 'RX 6', 'RX 7', 'RX 8', 'RX 9', 'Arc A', 'Arc B')) else (
                            2 if any(k in nm for k in ('GTX', 'Radeon', 'GeForce')) else 1)
                        ram = float(d.get('AdapterRAM') or 0) / (1024 ** 3)
                        if best is None or (score, ram) > (best[0], best[1]):
                            best = (score, ram, nm)
                    if best:
                        info['gpu_name'] = best[2]
                        info['vram_gb'] = round(max(best[1], 8.0), 1)
            except Exception:
                pass
    return info


def auto_performance_profile(hw: dict | None = None) -> tuple[str, dict[str, str]]:
    """Compute a recommended universal PC performance profile from detected hardware."""
    hw = hw or detect_hardware()
    vram = hw.get('vram_gb', 8.0)
    cores = hw.get('cpu_cores', 4)
    mw, mh = hw.get('mon_w', 1920), hw.get('mon_h', 1080)
    gpu = hw.get('gpu_name', '')

    if vram >= 12.0 and cores >= 8 and re.search(r'(RTX\s*(3080|3090|4070|4080|4090|5070|5080|5090)|RX\s*(6800|6900|7800|7900|9070))', gpu, re.I):
        tier = 'Ultra (High-End PC)'
        cfg = {
            'fullscreen': '1', 'window_size': f'{mw}x{mh}', 'vk_present': 'mailbox',
            'fps_limit': '60', 'upscaler': 'fsr', 'sharpness': '70', 'aniso': '16',
            'ue_res': '2160p' if mh >= 2160 else ('1440p' if mh >= 1440 else '1080p'),
            'ue_scale': '100', 'ue_quality': 'epic', 'ue_motion_blur': '0',
        }
    elif vram >= 8.0 and cores >= 6:
        tier = 'High (Recommended PC)'
        cfg = {
            'fullscreen': '1', 'window_size': f'{mw}x{mh}', 'vk_present': 'mailbox',
            'fps_limit': '60', 'upscaler': 'fsr', 'sharpness': '75', 'aniso': '8',
            'ue_res': '1440p' if mh >= 1440 else '1080p',
            'ue_scale': '100', 'ue_quality': 'high', 'ue_motion_blur': '0',
        }
    elif vram >= 6.0:
        tier = 'Balanced (1080p)'
        cfg = {
            'fullscreen': '1', 'window_size': f'{min(mw, 1920)}x{min(mh, 1080)}', 'vk_present': 'fifo',
            'fps_limit': '60', 'upscaler': 'fsr', 'sharpness': '80', 'aniso': '4',
            'ue_res': '1080p', 'ue_scale': '85', 'ue_quality': 'medium', 'ue_motion_blur': '0',
        }
    else:
        tier = 'Performance (Handheld / Low VRAM)'
        cfg = {
            'fullscreen': '1', 'window_size': f'{min(mw, 1280)}x{min(mh, 720)}', 'vk_present': 'fifo',
            'fps_limit': '30', 'upscaler': 'fsr', 'sharpness': '85', 'aniso': '2',
            'ue_res': '720p', 'ue_scale': '75', 'ue_quality': 'low', 'ue_motion_blur': '0',
        }
    return tier, cfg


# ---- Benchmark mode orchestration & result reader

def read_benchmark_report(game_dir: str | Path) -> dict | None:
    p = Path(game_dir) / 'benchmark-report.json'
    if not p.is_file():
        return None
    try:
        return json.loads(p.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return None


def benchmark_recommendation(report: dict) -> str:
    avg = float(report.get('avg_fps') or 0)
    low1 = float(report.get('low_1pct_fps') or 0)
    if avg >= 58 and low1 >= 48:
        return 'Smooth 60 FPS headroom — you can raise Render Resolution or Quality Preset.'
    if avg >= 45 and low1 >= 35:
        return 'Good performance — lower 3D Render Scale by 10-15% or Shadows one step for locked 60 FPS.'
    if avg >= 28:
        return 'Playable 30 FPS — for 60 FPS, drop UE Quality to Medium and 3D Scale to 75-85%.'
    return 'GPU/CPU bound — try Auto Performance Settings or 720p + FSR Upscaling.'


# ---- Universal Mods Manager (synced with runtime/mods.c and nx2navi.ini [mods])

def list_mods(game_dir: str | Path) -> list[dict]:
    """List mod subfolders in <game_dir>/mods with enabled state from nx2navi.ini."""
    gd = Path(game_dir)
    mdir = gd / 'mods'
    if not mdir.is_dir():
        return []
    ini = Nx2Ini(gd / 'nx2navi.ini')
    order = [x for x in ini.get('mods_order', '').split('|') if x]
    disabled = {x for x in ini.get('mods_disabled', '').split('|') if x}
    found = sorted([p.name for p in mdir.iterdir() if p.is_dir() and '|' not in p.name], key=str.lower)
    ordered = [n for n in order if n in found] + [n for n in found if n not in order]
    return [{'name': n, 'enabled': n not in disabled} for n in ordered]


def toggle_mod(game_dir: str | Path, name: str) -> bool:
    """Toggle a mod on/off in nx2navi.ini [mods] mods_disabled. Returns new enabled state."""
    gd = Path(game_dir)
    ini = Nx2Ini(gd / 'nx2navi.ini')
    disabled = [x for x in ini.get('mods_disabled', '').split('|') if x]
    if name in disabled:
        disabled = [x for x in disabled if x != name]
        enabled = True
    else:
        disabled.append(name)
        enabled = False
    ini.save({'mods_disabled': '|'.join(disabled)})
    return enabled
