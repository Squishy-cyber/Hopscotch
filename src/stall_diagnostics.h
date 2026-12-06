#ifndef BS_STALL_DIAGNOSTICS_H
#define BS_STALL_DIAGNOSTICS_H
#include <stdbool.h>
#include <stdint.h>
typedef enum {
    BS_STALL_INPUT,BS_STALL_LOGIC,BS_STALL_AUDIO,BS_STALL_SETUP,
    BS_STALL_VIEWS,BS_STALL_COMPOSE,BS_STALL_GUI,BS_STALL_REPLAY,
    BS_STALL_PRESENT,BS_STALL_ROOM,BS_STALL_OTHER,BS_STALL_PHASES
} BSStallPhase;
#if defined(BS_PROFILE_COMPILED_OUT) || !defined(__linux__)
static inline void BSStall_init(void) {}
static inline void BSStall_beginFrame(uint64_t frame,int room) {(void)frame;(void)room;}
static inline void BSStall_phase(BSStallPhase phase) {(void)phase;}
static inline void BSStall_endFrame(bool shown) {(void)shown;}
static inline void BSStall_report(void) {}
#else
void BSStall_init(void);
void BSStall_beginFrame(uint64_t frame,int room);
void BSStall_phase(BSStallPhase phase);
void BSStall_endFrame(bool shown);
void BSStall_report(void);
#endif
#endif
