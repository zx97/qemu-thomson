/*
 * QEMU Motorola 6809 CPU VMState
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "migration/vmstate.h"

static const VMStateDescription vmstate_6809_env = {
    .name = "env",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(a, CPU6809State),
        VMSTATE_UINT32(b, CPU6809State),
        VMSTATE_UINT32(x, CPU6809State),
        VMSTATE_UINT32(y, CPU6809State),
        VMSTATE_UINT32(u, CPU6809State),
        VMSTATE_UINT32(s, CPU6809State),
        VMSTATE_UINT32(pc, CPU6809State),
        VMSTATE_UINT32(dp, CPU6809State),
        VMSTATE_UINT32(cc, CPU6809State),
        VMSTATE_UINT32(cycles, CPU6809State),
        VMSTATE_END_OF_LIST()
    }
};

const VMStateDescription vmstate_6809_cpu = {
    .name = "cpu",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(parent_obj, CPU6809, 0, vmstate_cpu_common, CPUState),
        VMSTATE_STRUCT(env, CPU6809, 1, vmstate_6809_env, CPU6809State),
        VMSTATE_END_OF_LIST()
    }
};
