/*
 * QEMU Motorola 6809 instruction interpreter
 *
 * This is a complete 6809 instruction interpreter executed from a single
 * TCG helper.  It is deliberately simple: one instruction per translation
 * block, so the QEMU TCG frontend is only a wrapper.  TCG fast paths can be
 * added later without changing the semantics.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "cpu.h"
#include "exec/helper-proto.h"
#include "system/memory.h"
#include "system/address-spaces.h"
#include "accel/tcg/cpu-ldst.h"
#include "accel/tcg/getpc.h"
#include "opcodes.h"

/* ------------------------------------------------------------------ */
/* memory                                                             */
/* ------------------------------------------------------------------ */

/* Rate limit for the undefined-opcode warnings. */
static unsigned illegal_warned;

static inline uint8_t rd8(CPU6809State *env, uint32_t addr)
{
    return cpu_ldub_data_ra(env, addr & 0xffff, GETPC());
}

static inline uint16_t rd16(CPU6809State *env, uint32_t addr)
{
    return ((uint16_t)rd8(env, addr) << 8) | rd8(env, addr + 1);
}

static inline void wr8(CPU6809State *env, uint32_t addr, uint32_t value)
{
    cpu_stb_data_ra(env, addr & 0xffff, value & 0xff, GETPC());
}

static inline void wr16(CPU6809State *env, uint32_t addr, uint32_t value)
{
    wr8(env, addr, (value >> 8) & 0xff);
    wr8(env, addr + 1, value & 0xff);
}

static inline uint8_t fetch8(CPU6809State *env)
{
    uint8_t v = rd8(env, env->pc);
    env->pc = (env->pc + 1) & 0xffff;
    return v;
}

static inline uint16_t fetch16(CPU6809State *env)
{
    uint16_t hi = fetch8(env);
    uint16_t lo = fetch8(env);
    return (hi << 8) | lo;
}

static inline uint32_t get_d(CPU6809State *env)
{
    return ((env->a & 0xff) << 8) | (env->b & 0xff);
}

static inline void set_d(CPU6809State *env, uint32_t v)
{
    env->a = (v >> 8) & 0xff;
    env->b = v & 0xff;
}

/* ------------------------------------------------------------------ */
/* flags                                                              */
/* ------------------------------------------------------------------ */

static inline void set_nz8(CPU6809State *env, uint32_t v)
{
    env->cc &= ~(CC_N | CC_Z);
    if (v & 0x80) {
        env->cc |= CC_N;
    }
    if ((v & 0xff) == 0) {
        env->cc |= CC_Z;
    }
}

static inline void set_nz16(CPU6809State *env, uint32_t v)
{
    env->cc &= ~(CC_N | CC_Z);
    if (v & 0x8000) {
        env->cc |= CC_N;
    }
    if ((v & 0xffff) == 0) {
        env->cc |= CC_Z;
    }
}

/* Loads and stores affect N/Z, clear V, leave C untouched. */
static inline void set_nzv8(CPU6809State *env, uint32_t v)
{
    env->cc &= ~CC_V;
    set_nz8(env, v);
}

static inline void set_nzv16(CPU6809State *env, uint32_t v)
{
    env->cc &= ~CC_V;
    set_nz16(env, v);
}

/* ------------------------------------------------------------------ */
/* 8-bit arithmetic                                                   */
/* ------------------------------------------------------------------ */

enum AluKind {
    ALU_ADD, ALU_ADC, ALU_SUB, ALU_SBC, ALU_CMP,
    ALU_AND, ALU_OR, ALU_EOR, ALU_BIT
};

static uint32_t alu8(CPU6809State *env, enum AluKind kind,
                     uint32_t a, uint32_t b, uint32_t carry)
{
    int32_t r;

    a &= 0xff;
    b &= 0xff;

    switch (kind) {
    case ALU_ADD:
    case ALU_ADC:
        if (kind == ALU_ADD) {
            carry = 0;
        }
        r = a + b + carry;
        env->cc &= ~(CC_H | CC_N | CC_Z | CC_V | CC_C);
        if (((a & 0x0f) + (b & 0x0f) + carry) > 0x0f) {
            env->cc |= CC_H;
        }
        if (r > 0xff) {
            env->cc |= CC_C;
        }
        if ((~(a ^ b) & (a ^ (uint32_t)r)) & 0x80) {
            env->cc |= CC_V;
        }
        r &= 0xff;
        if (r & 0x80) {
            env->cc |= CC_N;
        }
        if (r == 0) {
            env->cc |= CC_Z;
        }
        return r;

    case ALU_SUB:
    case ALU_SBC:
    case ALU_CMP:
        if (kind == ALU_SUB || kind == ALU_CMP) {
            carry = 0;
        }
        r = a - b - carry;
        env->cc &= ~(CC_H | CC_N | CC_Z | CC_V | CC_C);
        if ((int32_t)(a & 0x0f) - (int32_t)(b & 0x0f) - (int32_t)carry < 0) {
            env->cc |= CC_H;
        }
        if (r < 0) {
            env->cc |= CC_C;
        }
        if (((a ^ b) & (a ^ (uint32_t)r)) & 0x80) {
            env->cc |= CC_V;
        }
        r &= 0xff;
        if (r & 0x80) {
            env->cc |= CC_N;
        }
        if (r == 0) {
            env->cc |= CC_Z;
        }
        return r;

    case ALU_AND:
    case ALU_OR:
    case ALU_EOR:
    case ALU_BIT:
        if (kind == ALU_AND || kind == ALU_BIT) {
            r = a & b;
        } else if (kind == ALU_OR) {
            r = a | b;
        } else {
            r = a ^ b;
        }
        env->cc &= ~CC_V;
        set_nz8(env, r);
        return r;
    }

    g_assert_not_reached();
}

/* ------------------------------------------------------------------ */
/* 16-bit arithmetic                                                  */
/* ------------------------------------------------------------------ */

static uint32_t alu16(CPU6809State *env, enum AluKind kind,
                      uint32_t a, uint32_t b)
{
    int32_t r;

    a &= 0xffff;
    b &= 0xffff;

    if (kind == ALU_ADD) {
        r = a + b;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (r > 0xffff) {
            env->cc |= CC_C;
        }
        if ((~(a ^ b) & (a ^ (uint32_t)r)) & 0x8000) {
            env->cc |= CC_V;
        }
    } else {
        r = a - b;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (r < 0) {
            env->cc |= CC_C;
        }
        if (((a ^ b) & (a ^ (uint32_t)r)) & 0x8000) {
            env->cc |= CC_V;
        }
    }

    r &= 0xffff;
    if (r & 0x8000) {
        env->cc |= CC_N;
    }
    if (r == 0) {
        env->cc |= CC_Z;
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* unary 8-bit operations                                             */
/* ------------------------------------------------------------------ */

enum UnaryKind {
    U_NEG, U_COM, U_LSR, U_ROR, U_ASR, U_ASL, U_ROL,
    U_DEC, U_INC, U_TST, U_CLR
};

static uint32_t unary8(CPU6809State *env, enum UnaryKind kind, uint32_t v)
{
    uint32_t r, c, cin;

    v &= 0xff;

    switch (kind) {
    case U_NEG:
        r = (-v) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (v != 0) {
            env->cc |= CC_C;
        }
        if (v == 0x80) {
            env->cc |= CC_V;
        }
        set_nz8(env, r);
        return r;

    case U_COM:
        r = (~v) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        env->cc |= CC_C;
        set_nz8(env, r);
        return r;

    case U_LSR:
        c = v & 1;
        r = (v >> 1) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (c) {
            env->cc |= CC_C;
        }
        set_nz8(env, r);
        if (((env->cc & CC_N) != 0) != ((env->cc & CC_C) != 0)) {
            env->cc |= CC_V;
        }
        return r;

    case U_ROR:
        cin = (env->cc & CC_C) ? 0x80 : 0;
        c = v & 1;
        r = ((v >> 1) | cin) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (c) {
            env->cc |= CC_C;
        }
        set_nz8(env, r);
        if (((env->cc & CC_N) != 0) != ((env->cc & CC_C) != 0)) {
            env->cc |= CC_V;
        }
        return r;

    case U_ASR:
        c = v & 1;
        r = ((v >> 1) | (v & 0x80)) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (c) {
            env->cc |= CC_C;
        }
        set_nz8(env, r);
        if (((env->cc & CC_N) != 0) != ((env->cc & CC_C) != 0)) {
            env->cc |= CC_V;
        }
        return r;

    case U_ASL:
        c = (v >> 7) & 1;
        r = (v << 1) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (c) {
            env->cc |= CC_C;
        }
        set_nz8(env, r);
        if (((env->cc & CC_N) != 0) != ((env->cc & CC_C) != 0)) {
            env->cc |= CC_V;
        }
        return r;

    case U_ROL:
        cin = (env->cc & CC_C) ? 1 : 0;
        c = (v >> 7) & 1;
        r = ((v << 1) | cin) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        if (c) {
            env->cc |= CC_C;
        }
        set_nz8(env, r);
        if (((env->cc & CC_N) != 0) != ((env->cc & CC_C) != 0)) {
            env->cc |= CC_V;
        }
        return r;

    case U_DEC:
        r = (v - 1) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V);
        if (v == 0x80) {
            env->cc |= CC_V;
        }
        set_nz8(env, r);
        return r;

    case U_INC:
        r = (v + 1) & 0xff;
        env->cc &= ~(CC_N | CC_Z | CC_V);
        if (v == 0x7f) {
            env->cc |= CC_V;
        }
        set_nz8(env, r);
        return r;

    case U_TST:
        /* TST (unlike CLR) does not touch the C flag: the TO8 BIOS keeps a
         * received bit in C across "TST <flag>" before rotating it in. */
        env->cc &= ~(CC_N | CC_Z | CC_V);
        set_nz8(env, v);
        return v;

    case U_CLR:
        env->cc &= ~(CC_N | CC_Z | CC_V | CC_C);
        env->cc |= CC_Z;
        return 0;
    }

    g_assert_not_reached();
}

/* ------------------------------------------------------------------ */
/* stack                                                              */
/* ------------------------------------------------------------------ */

static inline void push8(CPU6809State *env, uint32_t *sp, uint32_t v)
{
    *sp = (*sp - 1) & 0xffff;
    wr8(env, *sp, v);
}

static inline uint8_t pop8(CPU6809State *env, uint32_t *sp)
{
    uint8_t v = rd8(env, *sp);
    *sp = (*sp + 1) & 0xffff;
    return v;
}

static inline void push16(CPU6809State *env, uint32_t *sp, uint32_t v)
{
    push8(env, sp, v & 0xff);
    push8(env, sp, (v >> 8) & 0xff);
}

static inline uint16_t pop16(CPU6809State *env, uint32_t *sp)
{
    uint16_t hi = pop8(env, sp);
    uint16_t lo = pop8(env, sp);
    return (hi << 8) | lo;
}

static void psh(CPU6809State *env, uint8_t mask, bool use_u)
{
    uint32_t *sp = use_u ? &env->u : &env->s;

    if (mask & 0x80) {
        push16(env, sp, env->pc);
    }
    if (mask & 0x40) {
        push16(env, sp, use_u ? env->s : env->u);
    }
    if (mask & 0x20) {
        push16(env, sp, env->y);
    }
    if (mask & 0x10) {
        push16(env, sp, env->x);
    }
    if (mask & 0x08) {
        push8(env, sp, env->dp);
    }
    if (mask & 0x04) {
        push8(env, sp, env->b);
    }
    if (mask & 0x02) {
        push8(env, sp, env->a);
    }
    if (mask & 0x01) {
        push8(env, sp, env->cc);
    }
}

static void pul(CPU6809State *env, uint8_t mask, bool use_u)
{
    uint32_t *sp = use_u ? &env->u : &env->s;

    if (mask & 0x01) {
        env->cc = pop8(env, sp);
    }
    if (mask & 0x02) {
        env->a = pop8(env, sp);
    }
    if (mask & 0x04) {
        env->b = pop8(env, sp);
    }
    if (mask & 0x08) {
        env->dp = pop8(env, sp);
    }
    if (mask & 0x10) {
        env->x = pop16(env, sp);
    }
    if (mask & 0x20) {
        env->y = pop16(env, sp);
    }
    if (mask & 0x40) {
        if (use_u) {
            env->s = pop16(env, sp);
        } else {
            env->u = pop16(env, sp);
        }
    }
    if (mask & 0x80) {
        env->pc = pop16(env, sp);
    }
}

/* ------------------------------------------------------------------ */
/* interrupts                                                         */
/* ------------------------------------------------------------------ */

static void take_interrupt(CPU6809State *env, uint32_t vector,
                           bool entire, bool set_f)
{
    if (entire) {
        env->cc |= CC_E;
    } else {
        env->cc &= ~CC_E;
    }

    push16(env, &env->s, env->pc);
    if (entire) {
        push16(env, &env->s, env->u);
        push16(env, &env->s, env->y);
        push16(env, &env->s, env->x);
        push8(env, &env->s, env->dp);
        push8(env, &env->s, env->b);
        push8(env, &env->s, env->a);
    }
    push8(env, &env->s, env->cc);

    if (set_f) {
        env->cc |= CC_F;
    }
    env->cc |= CC_I;
    env->pc = rd16(env, vector) & 0xffff;
}

static void rti(CPU6809State *env)
{
    env->cc = pop8(env, &env->s);
    if (env->cc & CC_E) {
        env->a = pop8(env, &env->s);
        env->b = pop8(env, &env->s);
        env->dp = pop8(env, &env->s);
        env->x = pop16(env, &env->s);
        env->y = pop16(env, &env->s);
        env->u = pop16(env, &env->s);
        env->pc = pop16(env, &env->s);
    } else {
        env->pc = pop16(env, &env->s);
    }
}

void cpu6809_take_irq(CPU6809State *env, bool firq, bool nmi)
{
    if (nmi) {
        take_interrupt(env, 0xfffc, true, true);
    } else if (firq) {
        if (!(env->cc & CC_F)) {
            take_interrupt(env, 0xfff6, false, true);
        }
    } else {
        if (!(env->cc & CC_I)) {
            take_interrupt(env, 0xfff8, true, false);
        }
    }
}

/* ------------------------------------------------------------------ */
/* TFR / EXG                                                          */
/* ------------------------------------------------------------------ */

static uint32_t get_reg(CPU6809State *env, uint8_t code)
{
    switch (code & 0x0f) {
    case 0: return get_d(env);
    case 1: return env->x;
    case 2: return env->y;
    case 3: return env->u;
    case 4: return env->s;
    case 5: return env->pc;
    case 8: return env->a;
    case 9: return env->b;
    case 10: return env->cc;
    case 11: return env->dp;
    default: return 0;
    }
}

static void set_reg(CPU6809State *env, uint8_t code, uint32_t v)
{
    switch (code & 0x0f) {
    case 0: set_d(env, v); break;
    case 1: env->x = v & 0xffff; break;
    case 2: env->y = v & 0xffff; break;
    case 3: env->u = v & 0xffff; break;
    case 4: env->s = v & 0xffff; break;
    case 5: env->pc = v & 0xffff; break;
    case 8: env->a = v & 0xff; break;
    case 9: env->b = v & 0xff; break;
    case 10: env->cc = v & 0xff; break;
    case 11: env->dp = v & 0xff; break;
    }
}

static void tfr_exg(CPU6809State *env, uint8_t code, bool exg)
{
    uint8_t src = (code >> 4) & 0x0f;
    uint8_t dst = code & 0x0f;

    if (exg) {
        uint32_t a = get_reg(env, src);
        uint32_t b = get_reg(env, dst);
        set_reg(env, src, b);
        set_reg(env, dst, a);
    } else {
        set_reg(env, dst, get_reg(env, src));
    }
}

/* ------------------------------------------------------------------ */
/* indexed addressing                                                 */
/* ------------------------------------------------------------------ */

static uint32_t index_ea(CPU6809State *env, uint32_t *extra)
{
    uint8_t pb = fetch8(env);
    uint32_t *r;
    uint32_t ea;
    uint32_t off;

    switch (pb & 0x60) {
    case 0x00: r = &env->x; break;
    case 0x20: r = &env->y; break;
    case 0x40: r = &env->u; break;
    default:   r = &env->s; break;
    }

    if (!(pb & 0x80)) {
        off = pb & 0x1f;
        if (off & 0x10) {
            off |= 0xffffffe0;
        }
        *extra = 1;
        return (*r + off) & 0xffff;
    }

    switch (pb & 0x9f) {
    case 0x80: /* ,R+ */
        /* The postbyte encodes the auto-increment amount: one position for
         * ,R+ and two for ,R++ (MC6809 reference 2.2.5.3).  It never depends
         * on the operand size; using the size here made STD ,X+ advance X by
         * two, which orphans the byte just written. */
        ea = *r;
        *r = (*r + 1) & 0xffff;
        *extra = 2;
        break;
    case 0x81: /* ,R++ */
        ea = *r;
        *r = (*r + 2) & 0xffff;
        *extra = 3;
        break;
    case 0x82: /* ,-R */
        *r = (*r - 1) & 0xffff;
        ea = *r;
        *extra = 2;
        break;
    case 0x83: /* ,--R */
        *r = (*r - 2) & 0xffff;
        ea = *r;
        *extra = 3;
        break;
    case 0x84: /* ,R */
        ea = *r;
        *extra = 0;
        break;
    case 0x85: /* B,R: the accumulator holds a two's complement offset */
        off = env->b;
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = (*r + off) & 0xffff;
        *extra = 1;
        break;
    case 0x86: /* A,R: the accumulator holds a two's complement offset */
        off = env->a;
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = (*r + off) & 0xffff;
        *extra = 1;
        break;
    case 0x87: /* invalid */
        ea = *r;
        *extra = 0;
        break;
    case 0x88: /* n,R */
        off = fetch8(env);
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = (*r + off) & 0xffff;
        *extra = 1;
        break;
    case 0x89: /* nn,R */
        off = fetch16(env);
        ea = (*r + off) & 0xffff;
        *extra = 4;
        break;
    case 0x8a: /* invalid */
        ea = *r;
        *extra = 0;
        break;
    case 0x8b: /* D,R */
        ea = (*r + get_d(env)) & 0xffff;
        *extra = 4;
        break;
    case 0x8c: /* n,PCR */
        off = fetch8(env);
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = (env->pc + off) & 0xffff;
        *extra = 1;
        break;
    case 0x8d: /* nn,PCR */
        off = fetch16(env);
        ea = (env->pc + off) & 0xffff;
        *extra = 5;
        break;
    case 0x8e: /* invalid */
    case 0x8f: /* invalid */
        ea = *r;
        *extra = 0;
        break;

    case 0x90: /* invalid indirect */
    case 0x92:
    case 0x97:
    case 0x9a:
    case 0x9e:
        ea = rd16(env, *r);
        *extra = 3;
        break;
    case 0x91: /* [,R++] */
        ea = rd16(env, *r);
        *r = (*r + 2) & 0xffff;
        *extra = 6;
        break;
    case 0x93: /* [,--R] */
        *r = (*r - 2) & 0xffff;
        ea = rd16(env, *r);
        *extra = 6;
        break;
    case 0x94: /* [,R] */
        ea = rd16(env, *r);
        *extra = 3;
        break;
    case 0x95: /* [B,R] */
        off = env->b;
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = rd16(env, (*r + off) & 0xffff);
        *extra = 4;
        break;
    case 0x96: /* [A,R] */
        off = env->a;
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = rd16(env, (*r + off) & 0xffff);
        *extra = 4;
        break;
    case 0x98: /* [n,R] */
        off = fetch8(env);
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = rd16(env, (*r + off) & 0xffff);
        *extra = 4;
        break;
    case 0x99: /* [nn,R] */
        off = fetch16(env);
        ea = rd16(env, (*r + off) & 0xffff);
        *extra = 7;
        break;
    case 0x9b: /* [D,R] */
        ea = rd16(env, (*r + get_d(env)) & 0xffff);
        *extra = 7;
        break;
    case 0x9c: /* [n,PCR] */
        off = fetch8(env);
        if (off & 0x80) {
            off |= 0xffffff00;
        }
        ea = rd16(env, (env->pc + off) & 0xffff);
        *extra = 4;
        break;
    case 0x9d: /* [nn,PCR] */
        off = fetch16(env);
        ea = rd16(env, (env->pc + off) & 0xffff);
        *extra = 8;
        break;
    case 0x9f: /* [nn] */
        off = fetch16(env);
        ea = rd16(env, off);
        *extra = 5;
        break;
    default:
        ea = *r;
        *extra = 0;
        break;
    }

    return ea & 0xffff;
}

/* ------------------------------------------------------------------ */
/* branches                                                           */
/* ------------------------------------------------------------------ */

static bool branch_taken(CPU6809State *env, Op op)
{
    bool n = env->cc & CC_N;
    bool z = env->cc & CC_Z;
    bool v = env->cc & CC_V;
    bool c = env->cc & CC_C;

    switch (op) {
    case OP_BRA: case OP_LBRA: return true;
    case OP_BRN: case OP_LBRN: return false;
    case OP_BHI: case OP_LBHI: return !c && !z;
    case OP_BLS: case OP_LBLS: return c || z;
    case OP_BCC: case OP_LBCC: return !c;
    case OP_BCS: case OP_LBCS: return c;
    case OP_BNE: case OP_LBNE: return !z;
    case OP_BEQ: case OP_LBEQ: return z;
    case OP_BVC: case OP_LBVC: return !v;
    case OP_BVS: case OP_LBVS: return v;
    case OP_BPL: case OP_LBPL: return !n;
    case OP_BMI: case OP_LBMI: return n;
    case OP_BGE: case OP_LBGE: return n == v;
    case OP_BLT: case OP_LBLT: return n != v;
    case OP_BGT: case OP_LBGT: return !z && n == v;
    case OP_BLE: case OP_LBLE: return z || n != v;
    default: return false;
    }
}


/* ------------------------------------------------------------------ */
/* DAA / MUL / SEX                                                    */
/* ------------------------------------------------------------------ */

static void do_daa(CPU6809State *env)
{
    uint8_t a = env->a & 0xff;
    uint8_t msn = a & 0xf0;
    uint8_t lsn = a & 0x0f;
    unsigned cf = 0;
    unsigned t;

    /* BCD adjust, as in MAME's m6809 DAA: V is always cleared and C is
     * only set when the adjustment carries out of bit 7. */
    if (lsn > 0x09 || (env->cc & CC_H)) {
        cf |= 0x06;
    }
    if (msn > 0x80 && lsn > 0x09) {
        cf |= 0x60;
    }
    if (msn > 0x90 || (env->cc & CC_C)) {
        cf |= 0x60;
    }
    t = a + cf;
    env->cc &= ~CC_V;
    if (t & 0x0100) {
        env->cc |= CC_C;
    }
    env->a = t & 0xff;
    env->cc &= ~(CC_N | CC_Z);
    if (env->a & 0x80) {
        env->cc |= CC_N;
    }
    if (env->a == 0) {
        env->cc |= CC_Z;
    }
}

static void do_mul(CPU6809State *env)
{
    uint32_t r = (env->a & 0xff) * (env->b & 0xff);

    set_d(env, r & 0xffff);
    env->cc &= ~(CC_C | CC_Z);
    if (r & 0x80) {
        env->cc |= CC_C;
    }
    if ((r & 0xffff) == 0) {
        env->cc |= CC_Z;
    }
}

static void do_sex(CPU6809State *env)
{
    env->a = (env->b & 0x80) ? 0xff : 0x00;
    env->cc &= ~CC_V;
    set_nz16(env, get_d(env));
}

/* ------------------------------------------------------------------ */
/* step                                                               */
/* ------------------------------------------------------------------ */

void (*cpu6809_test_exit)(void);
void (*cpu6809_test_dump)(void);
bool cpu6809_test_terminator;
uint32_t cpu6809_cur_pc;
uint16_t cpu6809_stop_pc;
uint16_t cpu6809_jump_pc;

/* Debug: ring of the last instructions executed, dumped when the CPU hits
 * an undefined opcode.  Set TO770_PC_RING=1 to fill it; the cost is one
 * store per instruction, so it stays off unless a crash is investigated. */
#define PC_RING_SIZE 65536
static struct {
    uint16_t pc;
    uint8_t op;
} pc_ring[PC_RING_SIZE];
static unsigned pc_ring_idx;

static bool pc_ring_enabled(void)
{
    static int on = -1;

    if (on < 0) {
        on = getenv("TO770_PC_RING") != NULL;
    }
    return on;
}

static bool pc_ring_skip(uint16_t pc)
{
    static struct {
        uint16_t lo, hi;
    } ranges[8];
    static int nranges = -1;
    int i;

    if (nranges < 0) {
        const char *e = getenv("TO770_PC_RING_SKIP");

        nranges = 0;
        while (e && *e && nranges < 8) {
            unsigned a, b;

            if (sscanf(e, "%x-%x", &a, &b) != 2) {
                break;
            }
            ranges[nranges].lo = (uint16_t)a;
            ranges[nranges].hi = (uint16_t)b;
            nranges++;
            e = strchr(e, ',');
            if (!e) {
                break;
            }
            e++;
        }
    }
    for (i = 0; i < nranges; i++) {
        if (pc >= ranges[i].lo && pc <= ranges[i].hi) {
            return true;
        }
    }
    return false;
}

static void pc_ring_add(uint16_t pc, uint8_t op)
{
    if (pc_ring_skip(pc)) {
        return;
    }
    pc_ring[pc_ring_idx % PC_RING_SIZE].pc = pc;
    pc_ring[pc_ring_idx % PC_RING_SIZE].op = op;
    pc_ring_idx++;
}

static void pc_ring_dump(void)
{
    unsigned n = pc_ring_idx < PC_RING_SIZE ? pc_ring_idx : PC_RING_SIZE;
    unsigned i;

    if (!pc_ring_enabled() || !n) {
        return;
    }
    if (n > 20000) {
        n = 20000;
    }
    fprintf(stderr, "6809: last %u instructions (oldest first):\n", n);
    for (i = 0; i < n; i++) {
        unsigned k = (pc_ring_idx - n + i) % PC_RING_SIZE;

        fprintf(stderr, "  %04x %02x\n", pc_ring[k].pc, pc_ring[k].op);
    }
}

void cpu6809_pc_ring_dump(void)
{
    pc_ring_dump();
}

/* Debug: print the registers when the PC reaches one of the addresses in
 * TO770_TRACE_PCS ("E0C2,E0C9,A0AA").  Parsed once, then a cheap scan. */
static bool cpu6809_trace_pc(uint16_t pc)
{
    static uint16_t pcs[16];
    static int count = -1;
    int i;

    if (count < 0) {
        const char *s = getenv("TO770_TRACE_PCS");

        count = 0;
        while (s && *s && count < 16) {
            char *end;
            unsigned long v = strtoul(s, &end, 16);

            if (end == s) {
                break;
            }
            pcs[count++] = (uint16_t)v;
            s = (*end == ',') ? end + 1 : end;
        }
    }
    for (i = 0; i < count; i++) {
        if (pcs[i] == pc) {
            return true;
        }
    }
    return false;
}

void (*cpu6809_pc_hook)(uint16_t pc);
void (*cpu6809_cycle_hook)(CPU6809State *env);
void (*cpu6809_cycle_hook2)(CPU6809State *env);
bool (*cpu6809_cass_byte_hook)(CPU6809State *env);

static inline void call_cycle_hook(CPU6809State *env)
{
    if (cpu6809_cycle_hook) {
        cpu6809_cycle_hook(env);
    }
    if (cpu6809_cycle_hook2) {
        cpu6809_cycle_hook2(env);
    }
}

void HELPER(step)(CPU6809State *env)
{
    uint32_t start_pc = env->pc & 0xffff;

    if (cpu6809_pc_hook) {
        cpu6809_pc_hook((uint16_t)start_pc);
    }

    if (cpu6809_trace_pc(start_pc)) {
        fprintf(stderr,
                "trace pc=%04x A=%02x B=%02x X=%04x Y=%04x U=%04x "
                "S=%04x DP=%02x CC=%02x\n",
                start_pc, env->a, env->b, env->x, env->y, env->u, env->s,
                env->dp, env->cc);
    }
    cpu6809_cur_pc = start_pc;
    if (cpu6809_jump_pc && start_pc == cpu6809_stop_pc) {
        env->pc = cpu6809_jump_pc;
        cpu6809_jump_pc = 0;
        return;
    }
    uint8_t raw = fetch8(env);
    int page = 0;
    uint8_t opcode = raw;
    const Opcode *ins;
    uint32_t extra = 0;
    uint32_t ea = 0;
    uint32_t val8 = 0;
    uint32_t val16 = 0;
    uint32_t target = 0;
    uint32_t v;

    if (pc_ring_enabled()) {
        pc_ring_add(start_pc, raw);
    }
    if (raw == 0x10) {
        page = 1;
        opcode = fetch8(env);
    } else if (raw == 0x11) {
        page = 2;
        opcode = fetch8(env);
        /* DCMOTO's .k7 compatibility: the patched loader in those images
         * uses 0x11 0xF1 as a "read the next raw cassette byte" trap.  The
         * hook is only installed for images that carry that stub. */
        if (opcode == 0xf1 && cpu6809_cass_byte_hook &&
            cpu6809_cass_byte_hook(env)) {
            env->cycles += 6;
            call_cycle_hook(env);
            return;
        }
    }

    /* An undefined page 2/3 opcode executes as the page 1 instruction with
     * the same opcode, the prefix being discarded (MAME's m6809.lst does
     * exactly this: "undefined page 2/3 opcodes execute as page 1").  The
     * Loriciels tape loaders rely on it, e.g. 0x11 0xF1 is CMPB extended. */
    if (page != 0 && opcodes[page][opcode].op == OP_ILLEGAL) {
        page = 0;
    }

    if (page == 0 && opcode == 0x01) {
        if (cpu6809_test_terminator) {
            /* The differential harness ends a synthetic binary with 0x01. */
            if (cpu6809_test_exit) {
                cpu6809_test_exit();
            }
            exit(0);
        }
        /* Undocumented BRN: direct operand, three cycles, no effect.  The
         * MO5 ROM relies on it (MAME reads this slot as NEG direct, but
         * Coulom's dc6809emul and the ROM agree on BRN). */
        (void)fetch8(env);
        env->cycles += 3;
        call_cycle_hook(env);
        return;
    }

    ins = &opcodes[page][opcode];

    if (page == 0 && opcode == 0x02 && cpu6809_test_dump && start_pc == 0x0F00) {
        cpu6809_test_dump();
        return;
    }
    if (ins->op == OP_ILLEGAL) {
        if (cpu6809_test_terminator) {
            error_report("6809: illegal opcode %02x at %04x",
                         opcode, start_pc);
            exit(1);
        }
        /* Undefined opcode on a real machine.  Nothing in the 6809 traps
         * it: MAME decodes most of these holes as the instruction they
         * alias, with one direct operand byte.  We have no table entry for
         * them, so warn (rate-limited) and skip the operand instead of
         * killing the emulator.  A reset can legitimately land in leftover
         * RAM and execute data as code: the machine must stay observable,
         * exactly like a real one where it simply runs into the weeds. */
        if (illegal_warned < 8) {
            error_report("6809: undefined opcode %02x at %04x (pc=%04x "
                         "dp=%02x a=%02x b=%02x x=%04x u=%04x s=%04x)",
                         opcode, start_pc, env->pc & 0xffff,
                         env->dp & 0xff, env->a & 0xff, env->b & 0xff,
                         env->x & 0xffff, env->u & 0xffff, env->s & 0xffff);
            pc_ring_dump();
            if (pc_ring_enabled()) {
                uint8_t stk[24];
                unsigned i;

                address_space_read(&address_space_memory,
                                   (env->s & 0xffff), MEMTXATTRS_UNSPECIFIED,
                                   stk, sizeof(stk));
                fprintf(stderr, "6809: stack at %04x:",
                        env->s & 0xffff);
                for (i = 0; i < sizeof(stk); i++) {
                    fprintf(stderr, "%s%02x", (i % 8) ? " " : "  ", stk[i]);
                }
                fprintf(stderr, "\n");
            }
            illegal_warned++;
        }
        (void)fetch8(env);
        env->cycles += 2;
        call_cycle_hook(env);
        return;
    }

    switch (ins->mode) {
    case MODE_INH:
        break;
    case MODE_IMM8:
        val8 = fetch8(env);
        break;
    case MODE_IMM16:
        val16 = fetch16(env);
        break;
    case MODE_DIR:
        ea = ((env->dp & 0xff) << 8) | fetch8(env);
        break;
    case MODE_EXT:
        ea = fetch16(env);
        break;
    case MODE_IDX:
        ea = index_ea(env, &extra);
        break;
    case MODE_REL: {
        int8_t off = (int8_t)fetch8(env);
        target = (env->pc + off) & 0xffff;
        break;
    }
    case MODE_REL16: {
        int16_t off = (int16_t)fetch16(env);
        target = (env->pc + off) & 0xffff;
        break;
    }
    }

    if (ins->op == OP_PSHS || ins->op == OP_PULS ||
        ins->op == OP_PSHU || ins->op == OP_PULU) {
        extra = 2 * __builtin_popcount(val8 & 0xf0) +
                __builtin_popcount(val8 & 0x0f);
    }

    env->cycles += ins->cycles + extra;

    switch (ins->op) {
    case OP_NOP:
        break;

    case OP_SYNC:
        env_cpu(env)->halted = 1;
        break;

    case OP_CWAI:
        env->cc &= val8;
        env_cpu(env)->halted = 1;
        break;

    case OP_ORCC:
        env->cc |= val8;
        env->cc &= 0xff;
        break;

    case OP_ANDCC:
        env->cc &= val8;
        break;

    case OP_SEX:
        do_sex(env);
        break;

    case OP_MUL:
        do_mul(env);
        break;

    case OP_DAA:
        do_daa(env);
        break;

    case OP_ABX:
        env->x = (env->x + env->b) & 0xffff;
        break;

    case OP_TFR:
        tfr_exg(env, val8, false);
        break;

    case OP_EXG:
        tfr_exg(env, val8, true);
        break;

    case OP_PSHS:
        psh(env, val8, false);
        break;
    case OP_PULS:
        pul(env, val8, false);
        break;
    case OP_PSHU:
        psh(env, val8, true);
        break;
    case OP_PULU:
        pul(env, val8, true);
        break;

    case OP_LEAX:
        env->x = ea & 0xffff;
        env->cc &= ~CC_Z;
        if (env->x == 0) {
            env->cc |= CC_Z;
        }
        break;
    case OP_LEAY:
        env->y = ea & 0xffff;
        env->cc &= ~CC_Z;
        if (env->y == 0) {
            env->cc |= CC_Z;
        }
        break;
    case OP_LEAS:
        env->s = ea & 0xffff;
        break;
    case OP_LEAU:
        env->u = ea & 0xffff;
        break;

    /* ---- branches ---- */
    case OP_BRA: case OP_BRN: case OP_BHI: case OP_BLS:
    case OP_BCC: case OP_BCS: case OP_BNE: case OP_BEQ:
    case OP_BVC: case OP_BVS: case OP_BPL: case OP_BMI:
    case OP_BGE: case OP_BLT: case OP_BGT: case OP_BLE:
    case OP_LBRA: case OP_LBRN: case OP_LBHI: case OP_LBLS:
    case OP_LBCC: case OP_LBCS: case OP_LBNE: case OP_LBEQ:
    case OP_LBVC: case OP_LBVS: case OP_LBPL: case OP_LBMI:
    case OP_LBGE: case OP_LBLT: case OP_LBGT: case OP_LBLE:
        if (branch_taken(env, ins->op)) {
            /* LBRANCH costs one extra cycle in the reference core. */
            switch (ins->op) {
            case OP_LBRN: case OP_LBHI: case OP_LBLS: case OP_LBCC:
            case OP_LBCS: case OP_LBNE: case OP_LBEQ: case OP_LBVC:
            case OP_LBVS: case OP_LBPL: case OP_LBMI: case OP_LBGE:
            case OP_LBLT: case OP_LBGT: case OP_LBLE:
                env->cycles += 1;
                break;
            default:
                break;
            }
            env->pc = target;
        }
        break;

    case OP_BSR:
        push16(env, &env->s, env->pc);
        env->pc = target;
        break;
    case OP_LBSR:
        push16(env, &env->s, env->pc);
        env->pc = target;
        break;

    case OP_JMP:
        env->pc = ea & 0xffff;
        break;
    case OP_JSR:
        push16(env, &env->s, env->pc);
        env->pc = ea & 0xffff;
        if (ins->mode == MODE_IDX) {
            env->cycles += 2;
        }
        break;
    case OP_RTS:
        env->pc = pop16(env, &env->s);
        break;
    case OP_RTI:
        rti(env);
        env->cycles += (env->cc & CC_E) ? 12 : 3;
        break;

    case OP_SWI:
        take_interrupt(env, 0xfffa, true, false);
        break;
    case OP_SWI2:
        take_interrupt(env, 0xfff4, true, false);
        break;
    case OP_SWI3:
        take_interrupt(env, 0xfff2, true, false);
        break;

    /* ---- 8-bit loads/stores ---- */
    case OP_LDA:
        v = (ins->mode == MODE_IMM8) ? val8 : rd8(env, ea);
        env->a = v & 0xff;
        set_nzv8(env, env->a);
        break;
    case OP_LDB:
        v = (ins->mode == MODE_IMM8) ? val8 : rd8(env, ea);
        env->b = v & 0xff;
        set_nzv8(env, env->b);
        break;
    case OP_STA:
        wr8(env, ea, env->a);
        set_nzv8(env, env->a);
        break;
    case OP_STB:
        wr8(env, ea, env->b);
        set_nzv8(env, env->b);
        break;

    /* ---- 8-bit ALU on A ---- */
    case OP_ADDA: case OP_ADCA: case OP_SUBA: case OP_SBCA:
    case OP_CMPA: case OP_ANDA: case OP_ORA: case OP_EORA:
    case OP_BITA:
        v = (ins->mode == MODE_IMM8) ? val8 : rd8(env, ea);
        switch (ins->op) {
        case OP_ADDA: env->a = alu8(env, ALU_ADD, env->a, v, 0); break;
        case OP_ADCA: env->a = alu8(env, ALU_ADC, env->a, v,
                                    (env->cc & CC_C) ? 1 : 0); break;
        case OP_SUBA: env->a = alu8(env, ALU_SUB, env->a, v, 0); break;
        case OP_SBCA: env->a = alu8(env, ALU_SBC, env->a, v,
                                    (env->cc & CC_C) ? 1 : 0); break;
        case OP_CMPA: alu8(env, ALU_CMP, env->a, v, 0); break;
        case OP_ANDA: env->a = alu8(env, ALU_AND, env->a, v, 0); break;
        case OP_ORA:  env->a = alu8(env, ALU_OR, env->a, v, 0); break;
        case OP_EORA: env->a = alu8(env, ALU_EOR, env->a, v, 0); break;
        case OP_BITA: alu8(env, ALU_BIT, env->a, v, 0); break;
        }
        break;

    /* ---- 8-bit ALU on B ---- */
    case OP_ADDB: case OP_ADCB: case OP_SUBB: case OP_SBCB:
    case OP_CMPB: case OP_ANDB: case OP_ORB: case OP_EORB:
    case OP_BITB:
        v = (ins->mode == MODE_IMM8) ? val8 : rd8(env, ea);
        switch (ins->op) {
        case OP_ADDB: env->b = alu8(env, ALU_ADD, env->b, v, 0); break;
        case OP_ADCB: env->b = alu8(env, ALU_ADC, env->b, v,
                                    (env->cc & CC_C) ? 1 : 0); break;
        case OP_SUBB: env->b = alu8(env, ALU_SUB, env->b, v, 0); break;
        case OP_SBCB: env->b = alu8(env, ALU_SBC, env->b, v,
                                    (env->cc & CC_C) ? 1 : 0); break;
        case OP_CMPB: alu8(env, ALU_CMP, env->b, v, 0); break;
        case OP_ANDB: env->b = alu8(env, ALU_AND, env->b, v, 0); break;
        case OP_ORB:  env->b = alu8(env, ALU_OR, env->b, v, 0); break;
        case OP_EORB: env->b = alu8(env, ALU_EOR, env->b, v, 0); break;
        case OP_BITB: alu8(env, ALU_BIT, env->b, v, 0); break;
        }
        break;

    /* ---- 16-bit loads/stores ---- */
    case OP_LDD:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        set_d(env, v);
        set_nzv16(env, v);
        break;
    case OP_STD:
        wr16(env, ea, get_d(env));
        set_nzv16(env, get_d(env));
        break;
    case OP_LDX:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        env->x = v & 0xffff;
        set_nzv16(env, env->x);
        break;
    case OP_STX:
        wr16(env, ea, env->x);
        set_nzv16(env, env->x);
        break;
    case OP_LDY:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        env->y = v & 0xffff;
        set_nzv16(env, env->y);
        break;
    case OP_STY:
        wr16(env, ea, env->y);
        set_nzv16(env, env->y);
        break;
    case OP_LDU:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        env->u = v & 0xffff;
        set_nzv16(env, env->u);
        break;
    case OP_STU:
        wr16(env, ea, env->u);
        set_nzv16(env, env->u);
        break;
    case OP_LDS:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        env->s = v & 0xffff;
        set_nzv16(env, env->s);
        break;
    case OP_STS:
        wr16(env, ea, env->s);
        set_nzv16(env, env->s);
        break;

    /* ---- 16-bit arithmetic ---- */
    case OP_ADDD:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        set_d(env, alu16(env, ALU_ADD, get_d(env), v));
        break;
    case OP_SUBD:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        set_d(env, alu16(env, ALU_SUB, get_d(env), v));
        break;
    case OP_CMPD:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        alu16(env, ALU_SUB, get_d(env), v);
        break;
    case OP_CMPX:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        alu16(env, ALU_SUB, env->x, v);
        break;
    case OP_CMPY:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        alu16(env, ALU_SUB, env->y, v);
        break;
    case OP_CMPU:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        alu16(env, ALU_SUB, env->u, v);
        break;
    case OP_CMPS:
        v = (ins->mode == MODE_IMM16) ? val16 : rd16(env, ea);
        alu16(env, ALU_SUB, env->s, v);
        break;

    /* ---- unary, memory ---- */
    case OP_NEG: case OP_COM: case OP_LSR: case OP_ROR: case OP_ASR:
    case OP_ASL: case OP_ROL: case OP_DEC: case OP_INC: case OP_TST:
    case OP_CLR: case OP_XNC:
        v = rd8(env, ea);
        switch (ins->op) {
        case OP_NEG: v = unary8(env, U_NEG, v); break;
        case OP_COM: v = unary8(env, U_COM, v); break;
        case OP_XNC:
            v = unary8(env, (env->cc & CC_C) ? U_COM : U_NEG, v);
            break;
        case OP_LSR: v = unary8(env, U_LSR, v); break;
        case OP_ROR: v = unary8(env, U_ROR, v); break;
        case OP_ASR: v = unary8(env, U_ASR, v); break;
        case OP_ASL: v = unary8(env, U_ASL, v); break;
        case OP_ROL: v = unary8(env, U_ROL, v); break;
        case OP_DEC: v = unary8(env, U_DEC, v); break;
        case OP_INC: v = unary8(env, U_INC, v); break;
        case OP_TST: v = unary8(env, U_TST, v); break;
        case OP_CLR: v = unary8(env, U_CLR, v); break;
        }
        if (ins->op != OP_TST) {
            wr8(env, ea, v);
        }
        break;

    /* ---- unary, A/B ---- */
    case OP_NEGA: case OP_COMA: case OP_LSRA: case OP_RORA:
    case OP_ASRA: case OP_ASLA: case OP_ROLA: case OP_DECA:
    case OP_INCA: case OP_TSTA: case OP_CLRA: case OP_XNCA:
        switch (ins->op) {
        case OP_NEGA: env->a = unary8(env, U_NEG, env->a); break;
        case OP_COMA: env->a = unary8(env, U_COM, env->a); break;
        case OP_XNCA:
            env->a = unary8(env, (env->cc & CC_C) ? U_COM : U_NEG, env->a);
            break;
        case OP_LSRA: env->a = unary8(env, U_LSR, env->a); break;
        case OP_RORA: env->a = unary8(env, U_ROR, env->a); break;
        case OP_ASRA: env->a = unary8(env, U_ASR, env->a); break;
        case OP_ASLA: env->a = unary8(env, U_ASL, env->a); break;
        case OP_ROLA: env->a = unary8(env, U_ROL, env->a); break;
        case OP_DECA: env->a = unary8(env, U_DEC, env->a); break;
        case OP_INCA: env->a = unary8(env, U_INC, env->a); break;
        case OP_TSTA: unary8(env, U_TST, env->a); break;
        case OP_CLRA: env->a = unary8(env, U_CLR, env->a); break;
        }
        break;

    case OP_NEGB: case OP_COMB: case OP_LSRB: case OP_RORB:
    case OP_ASRB: case OP_ASLB: case OP_ROLB: case OP_DECB:
    case OP_INCB: case OP_TSTB: case OP_CLRB: case OP_XNCB:
        switch (ins->op) {
        case OP_NEGB: env->b = unary8(env, U_NEG, env->b); break;
        case OP_COMB: env->b = unary8(env, U_COM, env->b); break;
        case OP_XNCB:
            env->b = unary8(env, (env->cc & CC_C) ? U_COM : U_NEG, env->b);
            break;
        case OP_LSRB: env->b = unary8(env, U_LSR, env->b); break;
        case OP_RORB: env->b = unary8(env, U_ROR, env->b); break;
        case OP_ASRB: env->b = unary8(env, U_ASR, env->b); break;
        case OP_ASLB: env->b = unary8(env, U_ASL, env->b); break;
        case OP_ROLB: env->b = unary8(env, U_ROL, env->b); break;
        case OP_DECB: env->b = unary8(env, U_DEC, env->b); break;
        case OP_INCB: env->b = unary8(env, U_INC, env->b); break;
        case OP_TSTB: unary8(env, U_TST, env->b); break;
        case OP_CLRB: env->b = unary8(env, U_CLR, env->b); break;
        }
        break;

    default:
        error_report("6809: unimplemented opcode %02x at %04x",
                     opcode, start_pc);
        exit(1);
    }
    call_cycle_hook(env);
}
