// Universal Unreal Engine 5 command-line composer (fed into UECommandLine.txt by romfs.c ue_cmdline_overlay).
// Translates standard PC graphics settings (UE_RES, UE_SCALE, UE_QUALITY, UE_AA, UE_SHADOWS, UE_POSTPROCESS,
// UE_EFFECTS, UE_VIEW_DIST, UE_MOTION_BLUR, UE_DOF, UE_BLOOM) into UE5 -ResX/-ResY and -dpcvars=..., while
// preserving any user-supplied NX2NAVI_UE_ARGS verbatim at the end so manual overrides always win.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "ui/menu.h"

static void append_cvar(char *buf, size_t cap, int *n, const char *kv) {
    if (!kv || !*kv) return;
    size_t len = strlen(buf);
    if (len + strlen(kv) + 2 >= cap) return;
    if (*n > 0) buf[len++] = ',';
    memcpy(buf + len, kv, strlen(kv) + 1);
    (*n)++;
}

static int quality_level(const char *s) {
    if (!s || !*s || !strcmp(s, "game")) return -1;
    if (!strcmp(s, "low") || !strcmp(s, "0")) return 0;
    if (!strcmp(s, "medium") || !strcmp(s, "1")) return 1;
    if (!strcmp(s, "high") || !strcmp(s, "2")) return 2;
    if (!strcmp(s, "epic") || !strcmp(s, "3")) return 3;
    if (!strcmp(s, "cinematic") || !strcmp(s, "4")) return 4;
    return -1;
}

static int toggle_level(const char *s) {
    if (!s || !*s || !strcmp(s, "game")) return -1;
    if (!strcmp(s, "0") || !strcmp(s, "off")) return 0;
    if (!strcmp(s, "1") || !strcmp(s, "on")) return 1;
    return -1;
}

// Writes the composed UE5 arguments into out[cap]. Returns 1 if non-empty, 0 if nothing should be appended.
int ue_cmdline_extra(char *out, size_t cap) {
    if (!out || cap < 64) return 0;
    out[0] = 0;

    char cvars[1024] = {0};
    int nc = 0;
    char kv[64];

    // Resolution (-ResX=... -ResY=...)
    const char *res = cfg_value("NX2NAVI_UE_RES");
    int rw = 0, rh = 0;
    if (res && strcmp(res, "game")) {
        if (!strcmp(res, "720p")) rw = 1280, rh = 720;
        else if (!strcmp(res, "1080p")) rw = 1920, rh = 1080;
        else if (!strcmp(res, "1440p")) rw = 2560, rh = 1440;
        else if (!strcmp(res, "2160p")) rw = 3840, rh = 2160;
        else if (!strcmp(res, "window")) {
            if (!gfx_window_monitor_size(&rw, &rh) || rw < 640 || rh < 360) rw = 1920, rh = 1080;
        }
    }

    // 3D Render Scale (r.ScreenPercentage)
    int scale = cfg_int("NX2NAVI_UE_SCALE");
    if (cfg_is_set("NX2NAVI_UE_SCALE") && scale >= 50 && scale <= 200 && scale != 100) {
        snprintf(kv, sizeof kv, "r.ScreenPercentage=%d", scale);
        append_cvar(cvars, sizeof cvars, &nc, kv);
    }

    // Overall scalability preset (individual overrides below can refine it)
    int q_all = quality_level(cfg_value("NX2NAVI_UE_QUALITY"));
    int q_aa = quality_level(cfg_value("NX2NAVI_UE_AA"));
    int q_sh = quality_level(cfg_value("NX2NAVI_UE_SHADOWS"));
    int q_pp = quality_level(cfg_value("NX2NAVI_UE_POSTPROCESS"));
    int q_fx = quality_level(cfg_value("NX2NAVI_UE_EFFECTS"));
    int q_vd = quality_level(cfg_value("NX2NAVI_UE_VIEW_DIST"));

    if (q_all >= 0) {
        if (q_aa < 0) q_aa = q_all;
        if (q_sh < 0) q_sh = q_all;
        if (q_pp < 0) q_pp = q_all;
        if (q_fx < 0) q_fx = q_all;
        if (q_vd < 0) q_vd = q_all;
        snprintf(kv, sizeof kv, "sg.TextureQuality=%d", q_all);
        append_cvar(cvars, sizeof cvars, &nc, kv);
        snprintf(kv, sizeof kv, "sg.FoliageQuality=%d", q_all);
        append_cvar(cvars, sizeof cvars, &nc, kv);
        snprintf(kv, sizeof kv, "sg.GlobalIlluminationQuality=%d", q_all);
        append_cvar(cvars, sizeof cvars, &nc, kv);
        snprintf(kv, sizeof kv, "sg.ReflectionQuality=%d", q_all);
        append_cvar(cvars, sizeof cvars, &nc, kv);
    }
    if (q_aa >= 0) { snprintf(kv, sizeof kv, "sg.AntiAliasingQuality=%d", q_aa); append_cvar(cvars, sizeof cvars, &nc, kv); }
    if (q_sh >= 0) { snprintf(kv, sizeof kv, "sg.ShadowQuality=%d", q_sh); append_cvar(cvars, sizeof cvars, &nc, kv); }
    if (q_pp >= 0) { snprintf(kv, sizeof kv, "sg.PostProcessQuality=%d", q_pp); append_cvar(cvars, sizeof cvars, &nc, kv); }
    if (q_fx >= 0) { snprintf(kv, sizeof kv, "sg.EffectsQuality=%d", q_fx); append_cvar(cvars, sizeof cvars, &nc, kv); }
    if (q_vd >= 0) { snprintf(kv, sizeof kv, "sg.ViewDistanceQuality=%d", q_vd); append_cvar(cvars, sizeof cvars, &nc, kv); }

    int mb = toggle_level(cfg_value("NX2NAVI_UE_MOTION_BLUR"));
    if (mb >= 0) { snprintf(kv, sizeof kv, "r.MotionBlurQuality=%d", mb ? 3 : 0); append_cvar(cvars, sizeof cvars, &nc, kv); }
    int dof = toggle_level(cfg_value("NX2NAVI_UE_DOF"));
    if (dof >= 0) { snprintf(kv, sizeof kv, "r.DepthOfFieldQuality=%d", dof ? 2 : 0); append_cvar(cvars, sizeof cvars, &nc, kv); }
    int bloom = toggle_level(cfg_value("NX2NAVI_UE_BLOOM"));
    if (bloom >= 0) { snprintf(kv, sizeof kv, "r.BloomQuality=%d", bloom ? 5 : 0); append_cvar(cvars, sizeof cvars, &nc, kv); }

    size_t pos = 0;
    if (rw > 0 && rh > 0)
        pos += (size_t)snprintf(out + pos, cap - pos, "-ResX=%d -ResY=%d", rw, rh);
    if (nc > 0 && pos < cap - 16)
        pos += (size_t)snprintf(out + pos, cap - pos, "%s-dpcvars=%s", pos ? " " : "", cvars);

    const char *user_args = cfg_get("NX2NAVI_UE_ARGS");
    if (user_args && *user_args && pos < cap - 2)
        pos += (size_t)snprintf(out + pos, cap - pos, "%s%s", pos ? " " : "", user_args);

    return out[0] != 0;
}
