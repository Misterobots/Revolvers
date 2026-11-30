// (orbitals) Live split-screen side swap (NX2NAVI_SWAP_SPLITSCREEN=1): swaps Maki (normally Left) and Omura (normally
// Right) across horizontal 2-player split-screen panes while keeping outer-corner HUD prompts, center divider, and
// 3D world-space interaction markers aligned. Toggleable live at runtime from the Settings menu (F1 / Esc).
//
// Activated only when the linked main module matches Orbitals Digital Deluxe (SHA-256 34c40f1ac6cc2349...).
// All five hooks are installed via rt_dispatch_wrap at hostfn_seal() and check cfg_bool("NX2NAVI_SWAP_SPLITSCREEN")
// dynamically on each call so live toggling takes effect on the very next frame without restarting:
//   1. UOBGameViewportClient::LayoutPlayers (main+0x458d4c0): when ActiveSplitscreenType (+0x6d) == 1 (Left/Right
//      split), mirrors SplitscreenInfo[1].PlayerData[i].OriginX (+0x8, float) and ULocalPlayer::Origin.X (+0x80,
//      double) via 1.0 - OriginX - SizeX. Also refreshes any live UOrbSplitscreenSideWidget instances when toggled.
//   2. UOrbGameplayStatics::execGetPlayerViewportSplitscreenSide (main+0x44d4080): flips *RESULT_PARAM (0 <-> 1).
//   3. UOrbSplitscreenSideWidget::execOnBothPlayersJoined (main+0x44bf430): temporarily flips VisibleSide (+0x340)
//      around OnBothPlayersJoined (main+0x4670280) and records live widget pointers for instant live re-evaluation.
//   4. UOrbSplitscreenSubsystem::execGetScreenPercentage (main+0x44bfbc0): maps pct -> 1.0f - pct when Horizontal
//      split (+0x90 == 0) is active (+0xa4 != 0) so Blueprint divider widgets track asymmetric transitions.
//   5. ULocalPlayer::GetProjectionData (main+0x2f75b30): when called from UOrbWorldSpaceWidget::NativeTick
//      (ProjectWorldLocationToScreen at main+0x2dc2b30, caller main+0x464e734), temporarily restores unswapped
//      Origin.X because UOrbWorldSpaceWidget subtracts PaneOriginX based on hardcoded character identity (IsOmura).

#include <stdint.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "dispatch.h"
#include "host.h"
#include "platform/platform.h"

#define ORBITALS_MAIN_SHA256 "34c40f1ac6cc2349a1e1528e572ad8318fd534b2d4d5cbead4dc2d523dd02dd4"

#define OFF_LAYOUT_PLAYERS     0x458d4c0ull
#define OFF_EXEC_GET_SS_SIDE   0x44d4080ull
#define OFF_EXEC_BOTH_JOINED   0x44bf430ull
#define OFF_ON_BOTH_JOINED     0x4670280ull
#define OFF_EXEC_GET_SCR_PCT   0x44bfbc0ull
#define OFF_GET_PROJ_DATA      0x2f75b30ull

#define RET_PROJ_WORLD_TO_SCR  0x2dc2b30ull
#define RET_WORLD_SPACE_TICK   0x464e734ull

static uint64_t main_base;
static GuestFn orig_layout_players;
static GuestFn orig_get_ss_side;
static GuestFn orig_both_joined;
static GuestFn orig_get_scr_pct;
static GuestFn orig_get_proj_data;

#define MAX_SIDE_WIDGETS 64
static struct {
    uint64_t addr;
    uint64_t vtbl;
} side_widgets[MAX_SIDE_WIDGETS];
static int side_widget_ring;
static int last_swap_state = -1;

static inline int guest_ptr(uint64_t v) { return v >= 0x10000ull && v < RT_ADDRESS_LIMIT; }

static inline float u2f(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static inline uint32_t f2u(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static inline double u2d(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static inline uint64_t d2u(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static inline int swap_enabled(void) { return cfg_bool("NX2NAVI_SWAP_SPLITSCREEN"); }

static void track_side_widget(uint64_t w) {
    if (!guest_ptr(w)) return;
    uint64_t vt = 0;
    if (!plat_mem_read(w, &vt, sizeof vt) || !guest_ptr(vt)) return;
    for (int i = 0; i < MAX_SIDE_WIDGETS; i++) {
        if (side_widgets[i].addr == w) {
            side_widgets[i].vtbl = vt;
            return;
        }
    }
    for (int i = 0; i < MAX_SIDE_WIDGETS; i++) {
        if (!side_widgets[i].addr) {
            side_widgets[i].addr = w;
            side_widgets[i].vtbl = vt;
            return;
        }
    }
    side_widgets[side_widget_ring].addr = w;
    side_widgets[side_widget_ring].vtbl = vt;
    side_widget_ring = (side_widget_ring + 1) & (MAX_SIDE_WIDGETS - 1);
}

// Re-evaluates all live UOrbSplitscreenSideWidget instances on the Game Thread when the player toggles
// NX2NAVI_SWAP_SPLITSCREEN mid-gameplay so outer-corner HUD prompts flip immediately without reloading the map.
static void refresh_side_widgets(Cpu *c, int swap) {
    for (int i = 0; i < MAX_SIDE_WIDGETS; i++) {
        uint64_t w = side_widgets[i].addr;
        if (!guest_ptr(w)) continue;
        uint64_t vt = 0;
        uint32_t obj_flags = 0;
        // Validate UObject vtable and check RF_BeginDestroyed / RF_FinishDestroyed / Garbage bits (bits 29..30).
        if (!plat_mem_read(w, &vt, sizeof vt) || vt != side_widgets[i].vtbl ||
            !plat_mem_read(w + 0x8ull, &obj_flags, sizeof obj_flags) || (obj_flags & 0x60000000u) != 0) {
            side_widgets[i].addr = 0;
            side_widgets[i].vtbl = 0;
            continue;
        }
        uint8_t orig_side = LD8(w + 0x340ull);
        if (swap) ST8(w + 0x340ull, (uint8_t)(orig_side ^ 1u));
        Cpu saved = *c;
        rt_call(c, main_base + OFF_ON_BOTH_JOINED, 1, w);
        *c = saved;
        if (swap) ST8(w + 0x340ull, orig_side);
    }
}

static void w_layout_players(Cpu *c) {
    uint64_t vc = c->x[0];
    if (!orig_layout_players) return;
    orig_layout_players(c);

    int swap = swap_enabled();
    if (swap != last_swap_state) {
        int had_prev = (last_swap_state >= 0);
        last_swap_state = swap;
        if (had_prev) refresh_side_widgets(c, swap);
    }
    if (!swap || !guest_ptr(vc)) return;

    // ActiveSplitscreenType (+0x6d): 0 = None (title/menus/full-screen cutscenes), 1 = 2P Horizontal (Left/Right),
    // 2 = 2P Vertical (Top/Bottom). Only mirror horizontal Left/Right split-screen.
    uint8_t ss_type = LD8(vc + 0x6dull);
    if (ss_type != 1u) return;

    // 1. Mirror UGameViewportClient::SplitscreenInfo[1].PlayerData[i].OriginX (float at +0x8, SizeX at +0x0).
    uint64_t ss_data = LD64(vc + 0x58ull);
    int32_t ss_num = (int32_t)LD32(vc + 0x60ull);
    if (guest_ptr(ss_data) && ss_num > 1) {
        uint64_t info = ss_data + (1ull << 4);
        uint64_t pdata = LD64(info + 0x0ull);
        int32_t pnum = (int32_t)LD32(info + 0x8ull);
        if (guest_ptr(pdata) && pnum >= 2 && pnum <= 4) {
            for (int32_t i = 0; i < pnum; i++) {
                uint64_t pe = pdata + (uint64_t)i * 16ull;
                float sx = u2f(LD32(pe + 0x0ull));
                float ox = u2f(LD32(pe + 0x8ull));
                float nx = 1.0f - ox - sx;
                if (nx > -1e-5f && nx < 0.0f) nx = 0.0f;
                ST32(pe + 0x8ull, f2u(nx));
            }
        }
    }

    // 2. Mirror ULocalPlayer::Origin.X (double at +0x80, Size.X double at +0x90), resolved via
    //    vc->Outer (UEngine* at +0x20) -> WorldList (+0x1148/+0x1150) -> FWorldContext (+0x200 == vc) ->
    //    OwningGameInstance (+0x208) -> LocalPlayers (+0x38/+0x40), matching f_70035e1040.
    uint64_t eng = LD64(vc + 0x20ull);
    if (!guest_ptr(eng)) return;
    uint64_t wl_data = LD64(eng + 0x1148ull);
    int32_t wl_num = (int32_t)LD32(eng + 0x1150ull);
    uint64_t gi = 0;
    if (guest_ptr(wl_data) && wl_num > 0 && wl_num <= 64) {
        for (int32_t k = 0; k < wl_num; k++) {
            uint64_t wc = LD64(wl_data + (uint64_t)k * 8ull);
            if (guest_ptr(wc) && LD64(wc + 0x200ull) == vc) {
                gi = LD64(wc + 0x208ull);
                break;
            }
        }
    }
    if (!guest_ptr(gi)) return;
    uint64_t lp_data = LD64(gi + 0x38ull);
    int32_t lp_num = (int32_t)LD32(gi + 0x40ull);
    if (guest_ptr(lp_data) && lp_num >= 2 && lp_num <= 4) {
        for (int32_t i = 0; i < lp_num; i++) {
            uint64_t lp = LD64(lp_data + (uint64_t)i * 8ull);
            if (!guest_ptr(lp)) continue;
            double ox = u2d(LD64(lp + 0x80ull));
            double sx = u2d(LD64(lp + 0x90ull));
            double nx = 1.0 - ox - sx;
            if (nx > -1e-9 && nx < 0.0) nx = 0.0;
            ST64(lp + 0x80ull, d2u(nx));
        }
    }
}

static void w_get_ss_side(Cpu *c) {
    uint64_t res_ptr = c->x[2];
    if (!orig_get_ss_side) return;
    orig_get_ss_side(c);
    if (swap_enabled() && guest_ptr(res_ptr)) {
        ST8(res_ptr, (uint8_t)(LD8(res_ptr) ^ 1u));
    }
}

static void w_both_joined(Cpu *c) {
    uint64_t w = c->x[0];
    if (!orig_both_joined) return;
    if (guest_ptr(w)) {
        track_side_widget(w);
        int swap = swap_enabled();
        uint8_t orig_side = LD8(w + 0x340ull);
        if (swap) ST8(w + 0x340ull, (uint8_t)(orig_side ^ 1u));
        orig_both_joined(c);
        if (swap) ST8(w + 0x340ull, orig_side);
        return;
    }
    orig_both_joined(c);
}

static void w_get_scr_pct(Cpu *c) {
    uint64_t subsys = c->x[0];
    uint64_t res_ptr = c->x[2];
    if (!orig_get_scr_pct) return;
    orig_get_scr_pct(c);
    if (swap_enabled() && guest_ptr(subsys) && guest_ptr(res_ptr)) {
        // Direction (+0x90) == 0 is Horizontal (Left/Right); +0xa4 == 0 means split-screen is active (not single).
        // Even during transitions, mirroring [0..1] around 0.5 when Direction == 0 keeps Blueprint dividers exact.
        if (LD8(subsys + 0x90ull) == 0u) {
            float pct = u2f(LD32(res_ptr));
            if (pct >= 0.0f && pct <= 1.0f) {
                ST32(res_ptr, f2u(1.0f - pct));
            }
        }
    }
}

static void w_get_proj_data(Cpu *c) {
    if (!orig_get_proj_data) return;
    uint64_t lp = c->x[0];
    if (swap_enabled() && c->x[30] == main_base + RET_PROJ_WORLD_TO_SCR && guest_ptr(lp) && guest_ptr(c->x[29])) {
        uint64_t caller_lr = 0;
        if (plat_mem_read(c->x[29] + 8ull, &caller_lr, sizeof caller_lr) &&
            caller_lr == main_base + RET_WORLD_SPACE_TICK) {
            double ox = u2d(LD64(lp + 0x80ull));
            double sx = u2d(LD64(lp + 0x90ull));
            if (sx > 0.0 && sx < 0.9999) {
                double unswapped_ox = 1.0 - ox - sx;
                if (unswapped_ox > -1e-9 && unswapped_ox < 0.0) unswapped_ox = 0.0;
                ST64(lp + 0x80ull, d2u(unswapped_ox));
                orig_get_proj_data(c);
                ST64(lp + 0x80ull, d2u(ox));
                return;
            }
        }
    }
    orig_get_proj_data(c);
}

void orb_splitscreen_install(void) {
    int match = 0;
    for (int i = 0; i < rt_exefs_sha256_count; i++) {
        if (!strcmp(rt_exefs_sha256[i].file, "main") &&
            !strcasecmp(rt_exefs_sha256[i].sha256, ORBITALS_MAIN_SHA256)) {
            match = 1;
            break;
        }
    }
    if (!match) return;

    for (int i = 0; i < rt_layout_count; i++) {
        if (!strcmp(rt_layout[i].name, "main")) {
            main_base = rt_layout[i].base;
            break;
        }
    }
    if (!main_base) return;

    rt_dispatch_wrap(main_base + OFF_LAYOUT_PLAYERS,   w_layout_players, &orig_layout_players);
    rt_dispatch_wrap(main_base + OFF_EXEC_GET_SS_SIDE, w_get_ss_side,    &orig_get_ss_side);
    rt_dispatch_wrap(main_base + OFF_EXEC_BOTH_JOINED, w_both_joined,    &orig_both_joined);
    rt_dispatch_wrap(main_base + OFF_EXEC_GET_SCR_PCT, w_get_scr_pct,    &orig_get_scr_pct);
    rt_dispatch_wrap(main_base + OFF_GET_PROJ_DATA,    w_get_proj_data,  &orig_get_proj_data);
    rt_log("orb_splitscreen: live split-screen swap hooks installed (swap_splitscreen=%d)", swap_enabled());
}
