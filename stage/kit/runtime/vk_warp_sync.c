// Hardened SPIR-V compute pass for warp-synchronous shared-memory accesses.
//
// Translated Switch/Switch 2 compute shaders (e.g., UE5 Niagara GPU radix sort) can
// write to Workgroup memory from one lane and read from another within a warp without
// emitting a Vulkan barrier. Vulkan compilers and Volta+ independent thread scheduling
// require explicit Subgroup/Workgroup barriers to preserve lockstep ordering.
#include "vk_warp_sync.h"

#include <stdlib.h>
#include <string.h>

enum {
    SPV_MAGIC = 0x07230203u,
    SPV_MIN_VER = 0x10300u,
    SPV_BOUND_MAX = 0x3ffffdu,
    SPV_WORDS_MAX = 16000000ull,

    SPV_OP_MEMORY_MODEL = 14,
    SPV_OP_ENTRY_POINT = 15,
    SPV_OP_CAPABILITY = 17,
    SPV_OP_TYPE_INT = 21,
    SPV_OP_TYPE_POINTER = 32,
    SPV_OP_CONSTANT = 43,
    SPV_OP_FUNCTION = 54,
    SPV_OP_FUNCTION_PARAMETER = 55,
    SPV_OP_FUNCTION_END = 56,
    SPV_OP_FUNCTION_CALL = 57,
    SPV_OP_VARIABLE = 59,
    SPV_OP_LOAD = 61,
    SPV_OP_STORE = 62,
    SPV_OP_COPY_MEMORY = 63,
    SPV_OP_COPY_MEMORY_SIZED = 64,
    SPV_OP_ACCESS_CHAIN = 65,
    SPV_OP_IN_BOUNDS_ACCESS_CHAIN = 66,
    SPV_OP_PTR_ACCESS_CHAIN = 67,
    SPV_OP_IN_BOUNDS_PTR_ACCESS_CHAIN = 70,
    SPV_OP_DECORATE = 71,
    SPV_OP_COPY_OBJECT = 83,
    SPV_OP_SELECT = 169,
    SPV_OP_CONTROL_BARRIER = 224,
    SPV_OP_MEMORY_BARRIER = 225,
    SPV_OP_ATOMIC_LOAD = 227,
    SPV_OP_ATOMIC_STORE = 228,
    SPV_OP_ATOMIC_MAX_OP = 244,
    SPV_OP_PHI = 245,
    SPV_OP_LOOP_MERGE = 246,
    SPV_OP_SELECTION_MERGE = 247,
    SPV_OP_LABEL = 248,
    SPV_OP_BRANCH = 249,
    SPV_OP_BRANCH_CONDITIONAL = 250,
    SPV_OP_SWITCH = 251,
    SPV_OP_RETURN = 253,
    SPV_OP_RETURN_VALUE = 254,
    SPV_OP_UNREACHABLE = 255,

    SPV_ADDR_LOGICAL = 0,
    SPV_ADDR_PSB64 = 5348,
    SPV_MM_GLSL450 = 1,
    SPV_EXEC_GLCOMPUTE = 5,
    SPV_CAP_VAR_PTRS = 4442,
    SPV_SC_WORKGROUP = 4,
    SPV_DEC_ARRAY_STRIDE = 6,

    SPV_SCOPE_WORKGROUP = 2,
    SPV_SCOPE_SUBGROUP = 3,
    SPV_SEM_ACQ_REL_WG = 0x108u,
    SPV_SEM_ORDER_MASK = 0x18u,   // AcquireRelease (0x8) | SequentiallyConsistent (0x10)
    SPV_SEM_WG_MEM = 0x100u
};

enum {
    IDF_U32_TYPE = 1u << 0,
    IDF_I32_TYPE = 1u << 1,
    IDF_ARRAY_STRIDE = 1u << 2,
    IDF_WG_PTR_TYPE = 1u << 3,
    IDF_WG_PTR = 1u << 4,
    IDF_PTR_DYN = 1u << 5,
    IDF_IS_CONST = 1u << 6,
    IDF_EXEC_WG = 1u << 7
};

enum {
    ORD_EXEC_OK = 1u << 0,
    ORD_MEM_OK = 1u << 1,
    ORD_SEM_WG = 1u << 2
};

enum {
    EV_NONE = 0,
    EV_READ = 1,
    EV_WRITE = 2,
    EV_RMW = 3,
    EV_CB = 4,
    EV_MB = 5,
    EV_KIND_MASK = 7,
    EV_DYN = 8,

    EMIT_CB = 1,
    EMIT_MB = 2
};

typedef struct {
    uint64_t start, end;
    uint32_t succ[2];
    uint32_t merge;
    uint32_t in_deg;
    uint8_t nsucc;
    uint8_t has_wg_cb;
    uint8_t gen;
    uint8_t kill;
    uint8_t pending;
    uint8_t uniform;
} Block;

// Returns 1 if every path from `from` to any function exit passes through `target`.
static int post_dominates(const Block *blocks, uint32_t *vis, uint32_t *stack,
                          uint32_t *stamp, uint32_t from, uint32_t target) {
    if (from == target) return 1;
    uint32_t s = ++(*stamp);
    uint32_t top = 0;
    vis[from] = s;
    stack[top++] = from;
    while (top) {
        uint32_t u = stack[--top];
        if (!blocks[u].nsucc) return 0;   // Reached return/unreachable without hitting `target`
        for (uint8_t k = 0; k < blocks[u].nsucc; k++) {
            uint32_t nxt = blocks[u].succ[k];
            if (nxt != target && vis[nxt] != s) {
                vis[nxt] = s;
                stack[top++] = nxt;
            }
        }
    }
    return 1;
}

static int is_wg_ptr(const uint8_t *id_flags, uint32_t bound, uint32_t id) {
    return id < bound && (id_flags[id] & IDF_WG_PTR) != 0;
}

static int is_wg_dyn(const uint8_t *id_flags, uint32_t bound, uint32_t id) {
    return id < bound && (id_flags[id] & IDF_PTR_DYN) != 0;
}

uint32_t *spirv_warp_sync(const uint32_t *w, uint64_t n, uint32_t scope,
                          uint64_t *out_n, unsigned *controls, unsigned *memory) {
    if (controls) *controls = 0;
    if (memory) *memory = 0;
    if (!w || !out_n || n < 6 || w[0] != SPV_MAGIC || w[1] < SPV_MIN_VER ||
        !w[3] || w[3] > SPV_BOUND_MAX || n > SPV_WORDS_MAX ||
        (scope != SPV_SCOPE_WORKGROUP && scope != SPV_SCOPE_SUBGROUP))
        return NULL;

    uint32_t bound = w[3];
    uint8_t *id_flags = calloc(bound, 1);
    uint8_t *ord_flags = calloc(bound, 1);
    uint8_t *ev = calloc((size_t)n, 1);
    uint32_t *lbl_to_blk = calloc(bound, sizeof *lbl_to_blk);
    uint32_t cap_blocks = 64, n_blocks = 0;
    Block *blocks = calloc(cap_blocks, sizeof *blocks);
    uint32_t *vis = NULL, *stack = NULL;
    uint32_t *out = NULL;

    if (!id_flags || !ord_flags || !ev || !lbl_to_blk || !blocks) goto done;

    uint32_t entry_fn = 0, u32 = 0, scope_id = 0, sem_id = 0;
    uint64_t first_fn = 0;
    int model_ok = 0, entry_seen = 0, in_entry = 0, in_helper = 0, has_wg_access = 0;
    Block *cur_blk = NULL;

    for (uint64_t i = 5; i < n;) {
        const uint32_t *p = w + i;
        uint32_t op = p[0] & 0xffffu, len = p[0] >> 16;
        if (!len || i + len > n) goto done;

        if (op == SPV_OP_MEMORY_MODEL) {
            if (len != 3) goto done;
            model_ok = (p[1] == SPV_ADDR_LOGICAL || p[1] == SPV_ADDR_PSB64) && p[2] == SPV_MM_GLSL450;
        } else if (op == SPV_OP_ENTRY_POINT) {
            if (entry_fn || len < 4 || p[1] != SPV_EXEC_GLCOMPUTE || p[2] >= bound) goto done;
            entry_fn = p[2];
        } else if (op == SPV_OP_CAPABILITY && len == 2 && p[1] == SPV_CAP_VAR_PTRS) {
            goto done;
        } else if (op == SPV_OP_DECORATE && len >= 4 && p[1] < bound && p[2] == SPV_DEC_ARRAY_STRIDE) {
            id_flags[p[1]] |= IDF_ARRAY_STRIDE;
        } else if (op == SPV_OP_TYPE_INT && len == 4 && p[1] < bound && p[2] == 32) {
            if (p[3] == 0) {
                id_flags[p[1]] |= IDF_U32_TYPE;
                if (!u32) u32 = p[1];
            } else {
                id_flags[p[1]] |= IDF_I32_TYPE;
            }
        } else if (op == SPV_OP_TYPE_POINTER && len == 4 && p[1] < bound && p[2] == SPV_SC_WORKGROUP) {
            // Leave explicitly laid-out shared arrays untouched (VUID-StandaloneSpirv-None-10684).
            if (p[3] < bound && (id_flags[p[3]] & IDF_ARRAY_STRIDE)) goto done;
            id_flags[p[1]] |= IDF_WG_PTR_TYPE;
        } else if (op == SPV_OP_CONSTANT && len == 4 && p[1] < bound && p[2] < bound &&
                   (id_flags[p[1]] & (IDF_U32_TYPE | IDF_I32_TYPE))) {
            uint32_t val = p[3];
            id_flags[p[2]] |= IDF_IS_CONST;
            if (id_flags[p[1]] & IDF_U32_TYPE) {
                if (val == scope && !scope_id) scope_id = p[2];
                if (val == SPV_SEM_ACQ_REL_WG && !sem_id) sem_id = p[2];
            }
            if (val == SPV_SCOPE_WORKGROUP) {
                id_flags[p[2]] |= IDF_EXEC_WG;
                ord_flags[p[2]] |= ORD_EXEC_OK;
            } else if (scope == SPV_SCOPE_SUBGROUP && val == SPV_SCOPE_SUBGROUP) {
                ord_flags[p[2]] |= ORD_EXEC_OK;
            }
            if (val <= scope) ord_flags[p[2]] |= ORD_MEM_OK;
            if ((val & SPV_SEM_WG_MEM) && (val & SPV_SEM_ORDER_MASK)) ord_flags[p[2]] |= ORD_SEM_WG;
        } else if (op == SPV_OP_FUNCTION) {
            if (len != 5 || cur_blk || !entry_fn || !model_ok) goto done;
            if (!first_fn) first_fn = i;
            in_entry = (p[2] == entry_fn);
            in_helper = !in_entry;
            if (in_entry) entry_seen = 1;
        } else if (op == SPV_OP_FUNCTION_END) {
            if (cur_blk) goto done;
            in_entry = 0;
            in_helper = 0;
        }

        // Track every instruction that produces a Workgroup pointer value.
        if ((op == SPV_OP_VARIABLE || op == 1 /* OpUndef */ || op == 46 /* OpConstantNull */ ||
             ((in_entry || in_helper) && op != SPV_OP_FUNCTION && op != SPV_OP_FUNCTION_END &&
              op != SPV_OP_LABEL && op != 8 /* OpLine */ && op != 317 /* OpNoLine */)) &&
            len >= 3 && p[1] < bound && (id_flags[p[1]] & IDF_WG_PTR_TYPE) && p[2] < bound) {
            if (op == SPV_OP_VARIABLE) {
                id_flags[p[2]] |= IDF_WG_PTR;
            } else if (op == SPV_OP_ACCESS_CHAIN || op == SPV_OP_IN_BOUNDS_ACCESS_CHAIN ||
                       op == SPV_OP_PTR_ACCESS_CHAIN || op == SPV_OP_IN_BOUNDS_PTR_ACCESS_CHAIN) {
                if (len < (op == SPV_OP_PTR_ACCESS_CHAIN || op == SPV_OP_IN_BOUNDS_PTR_ACCESS_CHAIN ? 5u : 4u))
                    goto done;
                id_flags[p[2]] |= IDF_WG_PTR;
                int dyn = is_wg_dyn(id_flags, bound, p[3]);
                for (uint32_t k = 4; !dyn && k < len; k++) {
                    if (p[k] >= bound || !(id_flags[p[k]] & IDF_IS_CONST)) dyn = 1;
                }
                if (dyn) id_flags[p[2]] |= IDF_PTR_DYN;
            } else if (op == SPV_OP_COPY_OBJECT) {
                if (len < 4) goto done;
                id_flags[p[2]] |= IDF_WG_PTR;
                if (is_wg_dyn(id_flags, bound, p[3])) id_flags[p[2]] |= IDF_PTR_DYN;
            } else if (op == SPV_OP_SELECT || op == SPV_OP_PHI) {
                id_flags[p[2]] |= IDF_WG_PTR | IDF_PTR_DYN;
            } else {
                // Reject OpFunctionParameter, OpFunctionCall returning WG ptr, OpBitcast, etc.
                goto done;
            }
        }

        // Bail if a call passes a Workgroup pointer to a helper function.
        if (op == SPV_OP_FUNCTION_CALL) {
            for (uint32_t k = 4; k < len; k++) {
                if (is_wg_ptr(id_flags, bound, p[k])) goto done;
            }
        }

        if (in_helper) {
            if ((op == SPV_OP_LOAD && len >= 4 && is_wg_ptr(id_flags, bound, p[3])) ||
                (op == SPV_OP_STORE && len >= 3 && is_wg_ptr(id_flags, bound, p[1])) ||
                ((op == SPV_OP_COPY_MEMORY || op == SPV_OP_COPY_MEMORY_SIZED) && len >= 3 &&
                 (is_wg_ptr(id_flags, bound, p[1]) || is_wg_ptr(id_flags, bound, p[2]))) ||
                (op == SPV_OP_ATOMIC_LOAD && len >= 6 && is_wg_ptr(id_flags, bound, p[3])) ||
                (op == SPV_OP_ATOMIC_STORE && len >= 5 && is_wg_ptr(id_flags, bound, p[1])) ||
                (op > SPV_OP_ATOMIC_STORE && op <= SPV_OP_ATOMIC_MAX_OP && len >= 6 &&
                 is_wg_ptr(id_flags, bound, p[3]))) {
                goto done;
            }
        }

        if (in_entry) {
            if (op == SPV_OP_LABEL) {
                if (cur_blk || len != 2 || !p[1] || p[1] >= bound || lbl_to_blk[p[1]]) goto done;
                if (n_blocks == cap_blocks) {
                    if (cap_blocks > 0x10000000u) goto done;
                    cap_blocks *= 2u;
                    Block *nb = realloc(blocks, (size_t)cap_blocks * sizeof *blocks);
                    if (!nb) goto done;
                    blocks = nb;
                }
                cur_blk = &blocks[n_blocks];
                memset(cur_blk, 0, sizeof *cur_blk);
                cur_blk->start = i;
                lbl_to_blk[p[1]] = ++n_blocks;
            } else if (op != SPV_OP_FUNCTION && op != SPV_OP_FUNCTION_PARAMETER) {
                if (!cur_blk) goto done;
                if (op == SPV_OP_SELECTION_MERGE && len >= 2) {
                    cur_blk->merge = p[1];
                } else if (op == SPV_OP_LOOP_MERGE && len >= 3) {
                    cur_blk->merge = p[1];
                } else if (op == SPV_OP_BRANCH) {
                    if (len != 2) goto done;
                    cur_blk->succ[0] = p[1];
                    cur_blk->nsucc = 1;
                    cur_blk->end = i + len;
                    cur_blk = NULL;
                } else if (op == SPV_OP_BRANCH_CONDITIONAL) {
                    if (len < 4) goto done;
                    cur_blk->succ[0] = p[2];
                    cur_blk->succ[1] = p[3];
                    cur_blk->nsucc = 2;
                    cur_blk->end = i + len;
                    cur_blk = NULL;
                } else if (op == SPV_OP_SWITCH) {
                    goto done;
                } else if (op == SPV_OP_RETURN || op == SPV_OP_RETURN_VALUE || op == SPV_OP_UNREACHABLE) {
                    cur_blk->nsucc = 0;
                    cur_blk->end = i + len;
                    cur_blk = NULL;
                } else if (op == SPV_OP_LOAD && len >= 4 && is_wg_ptr(id_flags, bound, p[3])) {
                    ev[i] = (uint8_t)(EV_READ | (is_wg_dyn(id_flags, bound, p[3]) ? EV_DYN : 0));
                    has_wg_access = 1;
                } else if (op == SPV_OP_STORE && len >= 3 && is_wg_ptr(id_flags, bound, p[1])) {
                    ev[i] = (uint8_t)(EV_WRITE | (is_wg_dyn(id_flags, bound, p[1]) ? EV_DYN : 0));
                    cur_blk->gen = 1;
                    has_wg_access = 1;
                } else if ((op == SPV_OP_COPY_MEMORY || op == SPV_OP_COPY_MEMORY_SIZED) && len >= 3) {
                    int wd = is_wg_ptr(id_flags, bound, p[1]);
                    int ws = is_wg_ptr(id_flags, bound, p[2]);
                    if (wd || ws) {
                        uint8_t kind = (wd && ws) ? EV_RMW : (wd ? EV_WRITE : EV_READ);
                        int dyn = (wd && is_wg_dyn(id_flags, bound, p[1])) ||
                                  (ws && is_wg_dyn(id_flags, bound, p[2]));
                        ev[i] = (uint8_t)(kind | (dyn ? EV_DYN : 0));
                        if (wd) cur_blk->gen = 1;
                        has_wg_access = 1;
                    }
                } else if (op == SPV_OP_ATOMIC_LOAD && len >= 6 && is_wg_ptr(id_flags, bound, p[3])) {
                    ev[i] = (uint8_t)(EV_READ | (is_wg_dyn(id_flags, bound, p[3]) ? EV_DYN : 0));
                    has_wg_access = 1;
                } else if (op == SPV_OP_ATOMIC_STORE && len >= 5 && is_wg_ptr(id_flags, bound, p[1])) {
                    ev[i] = (uint8_t)(EV_WRITE | (is_wg_dyn(id_flags, bound, p[1]) ? EV_DYN : 0));
                    cur_blk->gen = 1;
                    has_wg_access = 1;
                } else if (op > SPV_OP_ATOMIC_STORE && op <= SPV_OP_ATOMIC_MAX_OP && len >= 6 &&
                           is_wg_ptr(id_flags, bound, p[3])) {
                    ev[i] = (uint8_t)(EV_RMW | (is_wg_dyn(id_flags, bound, p[3]) ? EV_DYN : 0));
                    cur_blk->gen = 1;
                    has_wg_access = 1;
                } else if (op == SPV_OP_CONTROL_BARRIER && len == 4 &&
                           p[1] < bound && p[2] < bound && p[3] < bound &&
                           (ord_flags[p[1]] & ORD_EXEC_OK) &&
                           (ord_flags[p[2]] & ORD_MEM_OK) &&
                           (ord_flags[p[3]] & ORD_SEM_WG)) {
                    ev[i] = EV_CB;
                    cur_blk->kill = 1;
                    cur_blk->gen = 0;
                    if (id_flags[p[1]] & IDF_EXEC_WG) cur_blk->has_wg_cb = 1;
                } else if (op == SPV_OP_MEMORY_BARRIER && len == 3 &&
                           p[1] < bound && p[2] < bound &&
                           (ord_flags[p[1]] & ORD_MEM_OK) &&
                           (ord_flags[p[2]] & ORD_SEM_WG)) {
                    ev[i] = EV_MB;
                }
            }
        }
        i += len;
    }

    if (!entry_seen || !first_fn || !u32 || !n_blocks || !has_wg_access || cur_blk) goto done;

    // Resolve block labels to 0-based block indices and build in-degrees.
    for (uint32_t b = 0; b < n_blocks; b++) {
        if (!blocks[b].end) goto done;
        for (uint8_t k = 0; k < blocks[b].nsucc; k++) {
            uint32_t lbl = blocks[b].succ[k];
            if (lbl >= bound || !lbl_to_blk[lbl]) goto done;
            uint32_t s = lbl_to_blk[lbl] - 1u;
            blocks[b].succ[k] = s;
            blocks[s].in_deg++;
        }
        if (blocks[b].merge) {
            uint32_t ml = blocks[b].merge;
            if (ml >= bound || !lbl_to_blk[ml]) goto done;
            blocks[b].merge = lbl_to_blk[ml] - 1u;
        } else {
            blocks[b].merge = UINT32_MAX;
        }
    }

    // Step A: Provably workgroup-uniform blocks.
    // Entry (0) and any block containing a Workgroup OpControlBarrier are uniform.
    // Uniformity propagates across unique-pred single-target branches and structured
    // selection/loop merges that post-dominate a uniform header.
    vis = calloc(n_blocks, sizeof *vis);
    stack = malloc((size_t)n_blocks * sizeof *stack);
    if (!vis || !stack) goto done;
    uint32_t stamp = 0;

    blocks[0].uniform = 1;
    for (uint32_t b = 0; b < n_blocks; b++) {
        if (blocks[b].has_wg_cb) blocks[b].uniform = 1;
    }
    int changed;
    do {
        changed = 0;
        for (uint32_t b = 0; b < n_blocks; b++) {
            if (!blocks[b].uniform) continue;
            if (blocks[b].nsucc == 1) {
                uint32_t s = blocks[b].succ[0];
                if (blocks[s].in_deg == 1 && !blocks[s].uniform) {
                    blocks[s].uniform = 1;
                    changed = 1;
                }
            }
            uint32_t m = blocks[b].merge;
            if (m != UINT32_MAX && !blocks[m].uniform &&
                post_dominates(blocks, vis, stack, &stamp, b, m)) {
                blocks[m].uniform = 1;
                changed = 1;
            }
        }
    } while (changed);

    // Step B: Cross-block pending shared-memory writes (killed by qualifying OpControlBarrier).
    do {
        changed = 0;
        for (uint32_t b = 0; b < n_blocks; b++) {
            if (!blocks[b].gen && (blocks[b].kill || !blocks[b].pending)) continue;
            for (uint8_t k = 0; k < blocks[b].nsucc; k++) {
                uint32_t s = blocks[b].succ[k];
                if (!blocks[s].pending) {
                    blocks[s].pending = 1;
                    changed = 1;
                }
            }
        }
    } while (changed);

    // Step C: Barrier placement decisions.
    unsigned nc = 0, nm = 0;
    for (uint32_t b = 0; b < n_blocks; b++) {
        int pend = blocks[b].pending;
        uint8_t prev = EV_NONE;
        int prev_dyn = 0;
        for (uint64_t i = blocks[b].start; i < blocks[b].end; i += w[i] >> 16) {
            uint8_t e = ev[i];
            ev[i] = 0;
            uint8_t kind = e & EV_KIND_MASK;
            int dyn = (e & EV_DYN) != 0;
            if (kind == EV_NONE) continue;
            if (kind == EV_CB) {
                prev = EV_NONE;
                pend = 0;
                prev_dyn = 0;
                continue;
            }
            if (kind == EV_MB) {
                pend = 0;
                continue;
            }
            int need_same = (prev != EV_NONE) && (prev == EV_RMW || kind == EV_RMW || prev != kind);
            if (pend) {
                if (blocks[b].uniform) {
                    ev[i] = EMIT_CB;
                    ++nc;
                } else {
                    ev[i] = EMIT_MB;
                    ++nm;
                }
                pend = 0;
            } else if (need_same && (dyn || prev_dyn || blocks[b].uniform)) {
                if (blocks[b].uniform) {
                    ev[i] = EMIT_CB;
                    ++nc;
                } else {
                    ev[i] = EMIT_MB;
                    ++nm;
                }
            }
            prev = kind;
            prev_dyn = dyn;
        }
    }
    if (!nc && !nm) goto done;

    // Step D: Emit patched SPIR-V with any missing constants right before first_fn.
    out = malloc((size_t)(n + 8ull + 4ull * nc + 3ull * nm) * sizeof *out);
    if (!out) goto done;
    memcpy(out, w, (size_t)first_fn * sizeof *out);
    uint64_t j = first_fn;
    uint32_t next_id = bound;
    if (!scope_id) {
        scope_id = next_id++;
        out[j++] = (4u << 16) | SPV_OP_CONSTANT;
        out[j++] = u32;
        out[j++] = scope_id;
        out[j++] = scope;
    }
    if (!sem_id) {
        sem_id = next_id++;
        out[j++] = (4u << 16) | SPV_OP_CONSTANT;
        out[j++] = u32;
        out[j++] = sem_id;
        out[j++] = SPV_SEM_ACQ_REL_WG;
    }
    out[3] = next_id;

    for (uint64_t i = first_fn; i < n;) {
        uint32_t len = w[i] >> 16;
        if (ev[i] == EMIT_CB) {
            out[j++] = (4u << 16) | SPV_OP_CONTROL_BARRIER;
            out[j++] = scope_id;
            out[j++] = scope_id;
            out[j++] = sem_id;
        } else if (ev[i] == EMIT_MB) {
            out[j++] = (3u << 16) | SPV_OP_MEMORY_BARRIER;
            out[j++] = scope_id;
            out[j++] = sem_id;
        }
        memcpy(out + j, w + i, (size_t)len * sizeof *out);
        j += len;
        i += len;
    }
    *out_n = j;
    if (controls) *controls = nc;
    if (memory) *memory = nm;

done:
    free(stack);
    free(vis);
    free(blocks);
    free(lbl_to_blk);
    free(ev);
    free(ord_flags);
    free(id_flags);
    return out;
}
