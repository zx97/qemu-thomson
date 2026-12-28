/*
 * QEMU Motorola 6809 CPU
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#ifndef TARGET_6809_CPU_H
#define TARGET_6809_CPU_H

#include "cpu-qom.h"
#include "exec/cpu-common.h"
#include "exec/cpu-interrupt.h"
#include "exec/mmu-access-type.h"
#include "migration/vmstate.h"

#ifdef CONFIG_USER_ONLY
#error "6809 does not support user mode emulation"
#endif

#define CPU_RESOLVING_TYPE TYPE_M6809_CPU

/* Condition code bits, E F H I N Z V C (6809 order). */
#define CC_C 0x01
#define CC_V 0x02
#define CC_Z 0x04
#define CC_N 0x08
#define CC_I 0x10
#define CC_H 0x20
#define CC_F 0x40
#define CC_E 0x80

#define CPU_INTERRUPT_FIRQ CPU_INTERRUPT_TGT_EXT_0
#define CPU_INTERRUPT_NMI  CPU_INTERRUPT_TGT_EXT_1

typedef struct CPUArchState {
    uint32_t a, b;       /* accumulators */
    uint32_t x, y, u, s; /* index / stack pointers */
    uint32_t pc;         /* program counter */
    uint32_t dp;         /* direct page */
    uint32_t cc;         /* condition codes */
    uint32_t cycles;     /* cumulative instruction cycles */
} CPU6809State;

struct ArchCPU {
    CPUState parent_obj;

    CPU6809State env;
};

struct CPU6809Class {
    CPUClass parent_class;

    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
};

extern const VMStateDescription vmstate_6809_cpu;
void cpu6809_translate_init(void);
void cpu6809_translate_code(CPUState *cs, TranslationBlock *tb,
                            int *max_insns, vaddr pc, void *host_pc);
extern void (*cpu6809_test_exit)(void);
extern void (*cpu6809_test_dump)(void);
extern bool cpu6809_test_terminator;
extern uint32_t cpu6809_cur_pc;
/* Optional boot trampoline: at stop_pc, jump to jump_pc instead. */
extern uint16_t cpu6809_stop_pc;
extern uint16_t cpu6809_jump_pc;
void cpu6809_cpu_do_interrupt(CPUState *cs);
/* Dump the instruction ring filled by TO770_PC_RING (debug). */
void cpu6809_pc_ring_dump(void);
/* Optional per-instruction hook (cassette fast load, machine side). */
extern void (*cpu6809_pc_hook)(uint16_t pc);
/* Called after every instruction with the updated cycle count (timers). */
extern void (*cpu6809_cycle_hook)(CPU6809State *env);
/* Second per-instruction cycle hook (video frame publish). */
extern void (*cpu6809_cycle_hook2)(CPU6809State *env);
/* DCMOTO .k7 compatibility: 0x11 0xF1 returns the next raw image byte in A. */
extern bool (*cpu6809_cass_byte_hook)(CPU6809State *env);
void cpu6809_take_irq(CPU6809State *env, bool firq, bool nmi);
bool cpu6809_cpu_exec_interrupt(CPUState *cs, int int_req);
void cpu6809_cpu_dump_state(CPUState *cs, FILE *f, int flags);
int cpu6809_cpu_gdb_read_register(CPUState *cs, GByteArray *buf, int reg);
int cpu6809_cpu_gdb_write_register(CPUState *cs, uint8_t *buf, int reg);
bool cpu6809_cpu_tlb_fill(CPUState *cs, vaddr addr, int size,
                          MMUAccessType access_type, int mmu_idx,
                          bool probe, uintptr_t retaddr);

#endif /* TARGET_6809_CPU_H */
