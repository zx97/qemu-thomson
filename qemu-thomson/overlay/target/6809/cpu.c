/*
 * QEMU Motorola 6809 CPU
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/qemu-print.h"
#include "qemu/error-report.h"
#include "exec/translation-block.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "exec/cpu-common.h"
#include "exec/cputlb.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "exec/memattrs.h"
#include "accel/tcg/cpu-ops.h"
#include "accel/tcg/cpu-loop.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysemu-cpu-ops.h"
#include "cpu.h"

static void cpu6809_set_pc(CPUState *cs, vaddr value)
{
    CPU6809State *env = cpu_env(cs);

    env->pc = value & 0xffff;
}

static vaddr cpu6809_get_pc(CPUState *cs)
{
    CPU6809State *env = cpu_env(cs);

    return env->pc & 0xffff;
}

static int cpu6809_mmu_index(CPUState *cs, bool ifetch)
{
    return 0;
}

static bool cpu6809_has_work(CPUState *cs)
{
    return false;
}

static TCGTBCPUState cpu6809_get_tb_cpu_state(CPUState *cs)
{
    CPU6809State *env = cpu_env(cs);

    return (TCGTBCPUState){ .pc = env->pc & 0xffff, .flags = 0 };
}

static void cpu6809_synchronize_from_tb(CPUState *cs,
                                        const TranslationBlock *tb)
{
    CPU6809State *env = cpu_env(cs);

    env->pc = tb->pc & 0xffff;
}

static void cpu6809_restore_state_to_opc(CPUState *cs,
                                         const TranslationBlock *tb,
                                         const uint64_t *data)
{
    CPU6809State *env = cpu_env(cs);

    env->pc = data[0] & 0xffff;
}

bool cpu6809_cpu_tlb_fill(CPUState *cs, vaddr addr, int size,
                          MMUAccessType access_type, int mmu_idx,
                          bool probe, uintptr_t retaddr)
{
    tlb_set_page(cs, addr & TARGET_PAGE_MASK, addr & TARGET_PAGE_MASK,
                 PAGE_READ | PAGE_WRITE | PAGE_EXEC, mmu_idx,
                 TARGET_PAGE_SIZE);
    return true;
}

/*
 * An external interrupt is only taken when its mask bit allows it.  The
 * request stays pending otherwise, which is what a level-driven IRQ line
 * needs: the 6846 timer keeps the line high until the handler clears CSR
 * bit 0 by reading TMSB/TLSB.
 */
bool cpu6809_cpu_exec_interrupt(CPUState *cs, int int_req)
{
    CPU6809State *env = cpu_env(cs);

    if (int_req & CPU_INTERRUPT_NMI) {
        cpu6809_cpu_do_interrupt(cs);
        return true;
    }
    if ((int_req & CPU_INTERRUPT_FIRQ) && !(env->cc & CC_F)) {
        cpu6809_cpu_do_interrupt(cs);
        return true;
    }
    if ((int_req & CPU_INTERRUPT_HARD) && !(env->cc & CC_I)) {
        cpu6809_cpu_do_interrupt(cs);
        return true;
    }
    return false;
}

void cpu6809_cpu_do_interrupt(CPUState *cs)
{
    CPU6809State *env = cpu_env(cs);
    bool nmi = cs->interrupt_request & CPU_INTERRUPT_NMI;
    bool firq = cs->interrupt_request & CPU_INTERRUPT_FIRQ;

    if (nmi) {
        cpu_reset_interrupt(cs, CPU_INTERRUPT_NMI);
    } else if (firq) {
        cpu_reset_interrupt(cs, CPU_INTERRUPT_FIRQ);
    } else {
        cpu_reset_interrupt(cs, CPU_INTERRUPT_HARD);
    }
    cs->halted = 0;
    cpu6809_take_irq(env, firq, nmi);
}

void cpu6809_cpu_dump_state(CPUState *cs, FILE *f, int flags)
{
    CPU6809State *env = cpu_env(cs);

    qemu_fprintf(f,
                 "PC=%04x A=%02x B=%02x X=%04x Y=%04x U=%04x S=%04x DP=%02x CC=%02x CY=%08x\n",
                 env->pc & 0xffff, env->a & 0xff, env->b & 0xff,
                 env->x & 0xffff, env->y & 0xffff, env->u & 0xffff,
                 env->s & 0xffff, env->dp & 0xff, env->cc & 0xff, env->cycles);
}

static void cpu6809_reset_hold(Object *obj, ResetType type)
{
    CPUState *cs = CPU(obj);
    CPU6809Class *ccc = M6809_CPU_GET_CLASS(obj);
    CPU6809State *env = cpu_env(cs);
    uint8_t vec[2] = { 0, 0 };

    if (ccc->parent_phases.hold) {
        ccc->parent_phases.hold(obj, type);
    }

    env->a = env->b = 0;
    env->x = env->y = env->u = 0;
    env->s = 0x1fff;
    env->dp = 0;
    env->cc = 0x50;
    env->cycles = 0;

    address_space_read(&address_space_memory, 0xfffe,
                       MEMTXATTRS_UNSPECIFIED, vec, sizeof(vec));
    env->pc = ((uint32_t)vec[0] << 8) | vec[1];
}

static ObjectClass *cpu6809_class_by_name(const char *cpu_model)
{
    return object_class_by_name(cpu_model);
}

static void cpu6809_realize(DeviceState *dev, Error **errp)
{
    CPUState *cs = CPU(dev);
    CPU6809Class *ccc = M6809_CPU_GET_CLASS(dev);
    Error *local_err = NULL;

    cpu_exec_realizefn(cs, &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }

    qemu_init_vcpu(cs);
    cpu_reset(cs);

    ccc->parent_realize(dev, errp);
}

/* IRQ line 0, FIRQ line 1, NMI line 2. */
static void cpu6809_set_irq(void *opaque, int irq, int level)
{
    CPUState *cs = CPU(opaque);
    int type;

    switch (irq) {
    case 0:
        type = CPU_INTERRUPT_HARD;
        break;
    case 1:
        type = CPU_INTERRUPT_FIRQ;
        break;
    default:
        type = CPU_INTERRUPT_NMI;
        break;
    }
    if (level) {
        cpu_interrupt(cs, type);
    } else {
        cpu_reset_interrupt(cs, type);
    }
}

static void cpu6809_init(Object *obj)
{
    qdev_init_gpio_in(DEVICE(obj), cpu6809_set_irq, 3);
}

#include "hw/core/sysemu-cpu-ops.h"

static const struct SysemuCPUOps cpu6809_sysemu_ops = {
    .has_work = cpu6809_has_work,
};

static const TCGCPUOps cpu6809_tcg_ops = {
    .guest_default_memory_order = TCG_MO_ALL,
    .mttcg_supported = false,

    .initialize = cpu6809_translate_init,
    .translate_code = cpu6809_translate_code,
    .get_tb_cpu_state = cpu6809_get_tb_cpu_state,
    .synchronize_from_tb = cpu6809_synchronize_from_tb,
    .restore_state_to_opc = cpu6809_restore_state_to_opc,
    .mmu_index = cpu6809_mmu_index,
    .tlb_fill = cpu6809_cpu_tlb_fill,
    .pointer_wrap = cpu_pointer_wrap_uint32,

    .cpu_exec_interrupt = cpu6809_cpu_exec_interrupt,
    .cpu_exec_halt = cpu6809_has_work,
    .cpu_exec_reset = cpu_reset,
    .do_interrupt = cpu6809_cpu_do_interrupt,
};

static void cpu6809_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    CPUClass *cc = CPU_CLASS(klass);
    CPU6809Class *ccc = M6809_CPU_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    device_class_set_parent_realize(dc, cpu6809_realize,
                                    &ccc->parent_realize);
    resettable_class_set_parent_phases(rc, NULL, cpu6809_reset_hold, NULL,
                                       &ccc->parent_phases);

    cc->class_by_name = cpu6809_class_by_name;
    cc->dump_state = cpu6809_cpu_dump_state;
    cc->set_pc = cpu6809_set_pc;
    cc->get_pc = cpu6809_get_pc;
    cc->sysemu_ops = &cpu6809_sysemu_ops;
    cc->gdb_read_register = cpu6809_cpu_gdb_read_register;
    cc->gdb_write_register = cpu6809_cpu_gdb_write_register;
    cc->gdb_num_core_regs = 9;
    dc->vmsd = &vmstate_6809_cpu;
    cc->tcg_ops = &cpu6809_tcg_ops;
}

static const TypeInfo cpu6809_cpu_info = {
    .name = TYPE_M6809_CPU,
    .parent = TYPE_CPU,
    .instance_size = sizeof(CPU6809),
    .instance_align = __alignof__(CPU6809),
    .instance_init = cpu6809_init,
    .abstract = false,
    .class_size = sizeof(CPU6809Class),
    .class_init = cpu6809_class_init,
};

static void cpu6809_cpu_register_types(void)
{
    type_register_static(&cpu6809_cpu_info);
}

type_init(cpu6809_cpu_register_types)
