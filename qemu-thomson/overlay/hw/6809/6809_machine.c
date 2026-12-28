/*
 * Thomson 6809 test machine (M0)
 *
 * A flat 64K RAM machine.  The test binary is loaded at address 0 with
 * -kernel; the 6809 reset vector at $FFFE is read from RAM (zero unless the
 * binary provides one), so a raw binary starting at 0 boots directly.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/loader.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "cpu.h"

static void machine_6809_init(MachineState *machine)
{
    unsigned i;

    /* Raw test binaries use 0x01 as the synthetic exit opcode. */
    cpu6809_test_terminator = true;

    if (!machine->ram) {
        error_report("thomson-6809: no RAM");
        exit(1);
    }

    memory_region_add_subregion(get_system_memory(), 0, machine->ram);

    /* Deterministic RAM pattern: data pages are reproducible in the oracles. */
    if (machine->ram_size >= 0x10000) {
        uint8_t *p = memory_region_get_ram_ptr(machine->ram);
        for (i = 0; i < 0x10000; i++) {
            p[i] = i & 0xff;
        }
        /* Test interrupt handler: RTI at $0F00, all vectors point to it. */
        p[0x0f00] = 0x3b;
        p[0xfff2] = 0x0f; p[0xfff3] = 0x00; /* SWI3 */
        p[0xfff4] = 0x0f; p[0xfff5] = 0x00; /* SWI2 */
        p[0xfff6] = 0x0f; p[0xfff7] = 0x00; /* FIRQ */
        p[0xfff8] = 0x0f; p[0xfff9] = 0x00; /* IRQ */
        p[0xfffa] = 0x0f; p[0xfffb] = 0x00; /* SWI */
        p[0xfffc] = 0x0f; p[0xfffd] = 0x00; /* NMI */
        p[0xfffe] = 0;
        p[0xffff] = 0;
    }

    if (machine->kernel_filename) {
        if (load_image_targphys(machine->kernel_filename, 0,
                                machine->ram_size, NULL) < 0) {
            error_report("thomson-6809: could not load '%s'",
                         machine->kernel_filename);
            exit(1);
        }
    }

    cpu_create(machine->cpu_type);
}

static void machine_6809_class_init(MachineClass *mc)
{
    mc->desc = "Thomson 6809 test machine";
    mc->init = machine_6809_init;
    mc->default_cpu_type = TYPE_M6809_CPU;
    mc->default_ram_size = 0x10000;
    mc->default_ram_id = "6809.ram";
    mc->max_cpus = 1;
    mc->no_serial = 1;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
}

DEFINE_MACHINE("thomson-6809", machine_6809_class_init)
