/*
 * QEMU Motorola 6809 CPU QOM header
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#ifndef TARGET_6809_CPU_QOM_H
#define TARGET_6809_CPU_QOM_H

#include "hw/core/cpu.h"

#define TYPE_M6809_CPU "6809-cpu"

OBJECT_DECLARE_CPU_TYPE(CPU6809, CPU6809Class, M6809_CPU)

#define CPU6809_CPU_TYPE_SUFFIX "-" TYPE_M6809_CPU
#define CPU6809_CPU_TYPE_NAME(name) (name CPU6809_CPU_TYPE_SUFFIX)

#endif /* TARGET_6809_CPU_QOM_H */
