/* Headless CI checkpoint JSON, telemetry, and stage-warp state. */

#ifndef PSP_RECOMP_CHECKPOINT_H
#define PSP_RECOMP_CHECKPOINT_H

#include <stdint.h>

void sr_checkpoint_init(void);
int sr_checkpoint_active(void);

int sr_warp_active(void);
const char *sr_warp_stage(void);
void sr_warp_mark_applied(void);

void sr_checkpoint_on_present(
    uint32_t present, uint32_t vblank,
    uint32_t fbaddr, int fmt, uint32_t stride);

void sr_checkpoint_note_module(
    const char *name, const char *path,
    uint32_t uid, uint32_t base, uint32_t size,
    uint32_t entry, uint32_t gp,
    int native, int hle_replaced,
    const char *dispatch_table);

void sr_checkpoint_note_nid(
    const char *library, uint32_t nid,
    const char *name, int implemented);

void sr_checkpoint_note_failure(const char *kind);

int sr_checkpoint_write(uint32_t reached_present, int exit_code);

#endif
