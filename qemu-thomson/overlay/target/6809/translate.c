/*
 * QEMU Motorola 6809 translation
 *
 * M0 uses a single helper per instruction: the helper is a complete 6809
 * interpreter, and the TCG frontend only dispatches it.  This keeps the
 * semantics testable against the Coulom/Pulsar oracles.  TCG fast paths can
 * be added later.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "exec/translation-block.h"
#include "tcg/tcg-op.h"
#include "exec/helper-proto.h"
#include "exec/helper-gen.h"
#include "exec/translator.h"

#define HELPER_H "helper.h"
#include "exec/helper-info.c.inc"
#undef HELPER_H

#define DISAS_JUMP DISAS_TARGET_0
#define DISAS_EXIT DISAS_TARGET_1

typedef struct DisasContext {
    DisasContextBase base;
} DisasContext;

static void cpu6809_tr_init_disas_context(DisasContextBase *db, CPUState *cs)
{
}

static void cpu6809_tr_tb_start(DisasContextBase *db, CPUState *cs)
{
}

static void cpu6809_tr_insn_start(DisasContextBase *db, CPUState *cs)
{
    DisasContext *ctx = container_of(db, DisasContext, base);

    tcg_gen_insn_start(ctx->base.pc_next, 0, 0);
}

static void cpu6809_tr_translate_insn(DisasContextBase *db, CPUState *cs)
{
    DisasContext *ctx = container_of(db, DisasContext, base);

    gen_helper_step(tcg_env);
    /* The helper performs the real fetch; this only gives the TB a size. */
    ctx->base.pc_next = (ctx->base.pc_next + 1) & 0xffff;
    ctx->base.is_jmp = DISAS_JUMP;
}

static void cpu6809_tr_tb_stop(DisasContextBase *db, CPUState *cs)
{
    DisasContext *ctx = container_of(db, DisasContext, base);

    switch (ctx->base.is_jmp) {
    case DISAS_JUMP:
        tcg_gen_lookup_and_goto_ptr();
        break;
    case DISAS_EXIT:
        tcg_gen_exit_tb(NULL, 0);
        break;
    case DISAS_NORETURN:
        break;
    default:
        g_assert_not_reached();
    }
}

static const TranslatorOps cpu6809_tr_ops = {
    .init_disas_context = cpu6809_tr_init_disas_context,
    .tb_start           = cpu6809_tr_tb_start,
    .insn_start         = cpu6809_tr_insn_start,
    .translate_insn     = cpu6809_tr_translate_insn,
    .tb_stop            = cpu6809_tr_tb_stop,
};

void cpu6809_translate_code(CPUState *cs, TranslationBlock *tb,
                            int *max_insns, vaddr pc, void *host_pc)
{
    DisasContext dc;

    translator_loop(cs, tb, max_insns, pc, host_pc, &cpu6809_tr_ops,
                    &dc.base, TCG_TYPE_VA);
}

void cpu6809_translate_init(void)
{
}
