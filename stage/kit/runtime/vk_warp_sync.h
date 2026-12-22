#pragma once
#include <stdint.h>

// Inserts Subgroup (scope=3) or Workgroup (scope=2) synchronization barriers around
// unsynchronized Workgroup shared-memory accesses in translated compute SPIR-V modules.
// Emits OpControlBarrier only in provably workgroup-uniform blocks and OpMemoryBarrier
// in non-uniform blocks. Returns malloc'd SPIR-V (caller frees) or NULL if unchanged/unsupported.
uint32_t *spirv_warp_sync(const uint32_t *w, uint64_t n, uint32_t scope,
                          uint64_t *out_n, unsigned *controls, unsigned *memory);
