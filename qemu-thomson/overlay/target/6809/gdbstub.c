/*
 * QEMU Motorola 6809 gdbstub
 *
 * Register order: A, B, X, Y, U, S, PC, DP, CC.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "gdbstub/helpers.h"
#include "qemu/bswap.h"

int cpu6809_cpu_gdb_read_register(CPUState *cs, GByteArray *buf, int n)
{
    CPU6809State *env = cpu_env(cs);

    switch (n) {
    case 0:
        return gdb_get_reg8(buf, env->a);
    case 1:
        return gdb_get_reg8(buf, env->b);
    case 2:
        return gdb_get_reg16(buf, env->x);
    case 3:
        return gdb_get_reg16(buf, env->y);
    case 4:
        return gdb_get_reg16(buf, env->u);
    case 5:
        return gdb_get_reg16(buf, env->s);
    case 6:
        return gdb_get_reg16(buf, env->pc);
    case 7:
        return gdb_get_reg8(buf, env->dp);
    case 8:
        return gdb_get_reg8(buf, env->cc);
    default:
        return 0;
    }
}

int cpu6809_cpu_gdb_write_register(CPUState *cs, uint8_t *mem_buf, int n)
{
    CPU6809State *env = cpu_env(cs);

    switch (n) {
    case 0:
        env->a = ldub_p(mem_buf);
        return 1;
    case 1:
        env->b = ldub_p(mem_buf);
        return 1;
    case 2:
        env->x = lduw_be_p(mem_buf);
        return 2;
    case 3:
        env->y = lduw_be_p(mem_buf);
        return 2;
    case 4:
        env->u = lduw_be_p(mem_buf);
        return 2;
    case 5:
        env->s = lduw_be_p(mem_buf);
        return 2;
    case 6:
        env->pc = lduw_be_p(mem_buf);
        return 2;
    case 7:
        env->dp = ldub_p(mem_buf);
        return 1;
    case 8:
        env->cc = ldub_p(mem_buf);
        return 1;
    default:
        return 0;
    }
}
