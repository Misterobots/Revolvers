// Recomp Achievements SDK Format v1 local-pipe integration (RecompLauncher RL_SESSION).
// When launched outside RecompLauncher (RL_SESSION unset), every call is a fast no-op.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void recomp_ach_init(void);
void recomp_ach_frame(uint64_t frame);
void recomp_ach_event(const char *name);
void recomp_ach_presence(const char *text);
void recomp_ach_save_loaded(void);
void recomp_ach_casual(const char *reason);
int recomp_ach_connected(void);

#ifdef __cplusplus
}
#endif
