/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengCs35l43.h"

typedef struct {Cs35Step *p; unsigned n;} P;
static void w(P *p, uint32_t reg, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Write, reg, 0, value};}
static void u(P *p, uint32_t reg, uint32_t mask, uint32_t value) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Update, reg, mask, value & mask};}
static void r(P *p, uint32_t reg) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35Read, reg, 0, 0};}
static void d(P *p, uint32_t ms) {if (p->n < CS35_MAX_STEPS) p->p[p->n++] = (Cs35Step){Cs35DelayMs, 0, 0, ms};}

static void board_init(P *program)
{
    P p = *program;
    r(&p, CS35_DEVID);
    r(&p, CS35_REVID);
    /* Errata the vendor applies after reset. */
    w(&p, CS35_TST_DAC_MSM_CONFIG, 0x11330000u);
    w(&p, CS35_BST_RSVD_1, 0x50000802u);
    /* Interrupts stay masked: the owner reads the status registers. */
    w(&p, CS35_IRQ1_MASK_1, 0xffffffffu);
    w(&p, CS35_IRQ1_MASK_2, 0xffffffffu);
    w(&p, CS35_IRQ1_MASK_3, 0xffffffffu);
    /* DC input watchdog on, threshold 1. */
    u(&p, CS35_ALIVE_DCIN_WD, 0x7fu, 1u << 1 | 1u);
    /* Board values: Class-H boost default (LIM_EN=0), 4 A boost inductor peak current, SDOUT high impedance when unused,
     * GPIO2 push-pull active low, brownout protection (threshold 8, attack volume 5, maximum attenuation 3). */
    u(&p, CS35_VBST_CTL_2, 0x04u, 0u);
    u(&p, CS35_BST_IPK_CTL, 0x7fu, (4000u - 1600u) / 50u + 0x10u);
    u(&p, CS35_ASP_CONTROL3, 0x3u, 0x3u);
    u(&p, CS35_GPIO_PAD_CONTROL, 0x07000000u, 4u << 24);
    u(&p, CS35_VPBR_CONFIG, 0x00ffff1fu, 0u << 21 | 0u << 19 | 0u << 16 | 5u << 12 | 3u << 8 | 8u);
    u(&p, CS35_BLOCK_ENABLES2, 0x1000u, 0x1000u);
    *program = p;
}

unsigned cs35_init_program_amp(Cs35Step *out, unsigned slot, unsigned amp)
{
    P p = {out, 0};
    board_init(&p);
    /* Serial port: I2S, clock and frame from the SoC, 16-bit slots and words, 48 kHz. */
    u(&p, CS35_ASP_CONTROL2, 0xff000000u | 0x700u | 0x40u | 0x10u | 0x4u | 0x1u, 16u << 24 | 2u << 8);
    u(&p, CS35_ASP_DATA_CONTROL5, 0x3fu, 16u);
    u(&p, CS35_GLOBAL_SAMPLE_RATE, 0x1fu, 0x03u);
    /* The PLL locks to the 1.536 MHz bit clock (reference select 0); frequency code 0x1B, FS monitor windows 71 and 115. */
    u(&p, CS35_REFCLK_INPUT, 0x800u, 0x800u);
    u(&p, CS35_REFCLK_INPUT, 0x7e0u, 0x1bu << 5);
    u(&p, CS35_REFCLK_INPUT, 0x10u, 0);
    u(&p, CS35_REFCLK_INPUT, 0x7u, 0);
    u(&p, CS35_REFCLK_INPUT, 0x800u, 0);
    u(&p, CS35_REFCLK_INPUT, 0x10u, 0x10u);
    w(&p, CS35_FS_MON_0, 71u | 115u << 12);
    /* The amplifier plays ASP RX1 directly; this amplifier's slot; gain with ZC (tweeters -6 dB without Halo crossover); HPF + 4 ms ramp. */
    const unsigned gain = cs35_is_tweeter(amp) ? CS35_LEGACY_TWEETER_GAIN_DB : CS35_GAIN_DB;
    u(&p, CS35_DACPCM1_INPUT, 0x3fu, 0x08u);
    u(&p, CS35_ASP_FRAME_CONTROL5, 0x3fu, slot);
    u(&p, CS35_AMP_GAIN, CS35_AMP_GAIN_ZC | 0x3e0u, CS35_AMP_GAIN_ZC | (gain << 5));
    u(&p, CS35_AMP_CTRL, CS35_AMP_HPF_EN | 0x7u, CS35_AMP_HPF_EN | 4u);
    return p.n;
}

unsigned cs35_init_program(Cs35Step *out, unsigned slot)
{
    return cs35_init_program_amp(out, slot, 0u);
}

unsigned cs35_stock_transport_program(Cs35Step *out, unsigned rx1, unsigned rx2, unsigned gain)
{
    if (!out || rx1 > 3 || rx2 != rx1 + 4 || gain != CS35_GAIN_DB) return 0;
    P p = {out, 0};
    /* All later work, including failed/partial firmware loads, stays silent. */
    u(&p, CS35_BLOCK_ENABLES, 1u, 0);
    w(&p, CS35_GLOBAL_ENABLES, 0);
    u(&p, CS35_DACPCM1_INPUT, 0x3fu, 0);
    u(&p, CS35_ASP_ENABLES1, 0x3000fu, 0);
    board_init(&p);
    /* Manufacturer hw_params: channels > 2 selects DSP_A, NB_NF, slave.
     * Word length and physical container width are distinct. */
    u(&p, CS35_ASP_CONTROL2, 0xffff0755u, 32u << 24 | 32u << 16);
    u(&p, CS35_ASP_DATA_CONTROL5, 0x3fu, 24);
    u(&p, CS35_ASP_DATA_CONTROL1, 0x3fu, 24);
    u(&p, CS35_GLOBAL_SAMPLE_RATE, 0x1fu, 3);
    /* 4 * 48000 * 32 = 6144000 Hz; vendor PLL table entry 0x28. */
    u(&p, CS35_REFCLK_INPUT, 0x800u, 0x800u);
    u(&p, CS35_REFCLK_INPUT, 0x7e0u, 0x28u << 5);
    u(&p, CS35_REFCLK_INPUT, 0x10u, 0);
    u(&p, CS35_REFCLK_INPUT, 7u, 0);
    u(&p, CS35_REFCLK_INPUT, 0x800u, 0);
    u(&p, CS35_REFCLK_INPUT, 0x10u, 0x10u);
    w(&p, CS35_FS_MON_0, 18u | 33u << 12);
    /* DSP sensor inputs follow dsp_init. PCM remains Zero until qualification. */
    const uint32_t sources[] = {0x08u, 0x09u, 0x29u, 0x19u, 0x18u, 0x28u};
    for (unsigned i = 0; i < 6; ++i) w(&p, 0x4c40u + 4u * i, sources[i]);
    u(&p, CS35_ASP_FRAME_CONTROL5, 0x3f3fu, rx1 | rx2 << 8);
    u(&p, CS35_AMP_GAIN, CS35_AMP_GAIN_ZC | 0x3e0u, CS35_AMP_GAIN_ZC | (gain << 5));
    u(&p, CS35_AMP_CTRL, CS35_AMP_HPF_EN | 7u, CS35_AMP_HPF_EN | 4u);
    return p.n;
}

unsigned cs35_stock_amp_program(Cs35Step *out, const Cs35StockAmp *s)
{
    if (!s || s->noise_gate > 0x3fff || s->dre > 1 || s->tx_mask > 15) return 0;
    uint32_t slots = 0, enabled = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (s->tx_slots[i] > 7 || (s->tx_sources[i] != 0 && s->tx_sources[i] != 0x36)) return 0;
        slots |= s->tx_slots[i] << (8 * i);
        if (s->tx_sources[i]) enabled |= 1u << i;
    }
    if (enabled != s->tx_mask) return 0;
    const unsigned n = cs35_stock_transport_program(out, s->rx1, s->rx2, s->gain);
    if (!n || n + 7 > CS35_MAX_STEPS) return 0;
    P p = {out, n};
    for (unsigned i = 0; i < 4; ++i) u(&p, 0x4c20 + 4 * i, 0x3f, s->tx_sources[i]);
    u(&p, 0x4810, 0x3f3f3f3f, slots);
    u(&p, 0x6808, 0x3fff, s->noise_gate);
    u(&p, CS35_BLOCK_ENABLES2, 0x100000, s->dre << 20);
    return p.n;
}

unsigned cs35_power_up_program(Cs35Step *out)
{
    P p = {out, 0};
    u(&p, CS35_ASP_ENABLES1, 1u << 16, 1u << 16);
    w(&p, CS35_TEST_KEY, 0x55u);
    w(&p, CS35_TEST_KEY, 0xaau);
    w(&p, 0x2084u, 0x000f1aa0u);
    w(&p, CS35_TEST_KEY, 0xccu);
    w(&p, CS35_TEST_KEY, 0x33u);
    w(&p, CS35_GLOBAL_ENABLES, 1u);
    u(&p, CS35_BLOCK_ENABLES, 1u, 1u);
    return p.n;
}

unsigned cs35_power_down_program(Cs35Step *out)
{
    P p = {out, 0};
    u(&p, CS35_BLOCK_ENABLES, 1u, 0);
    w(&p, CS35_TEST_KEY, 0x55u);
    w(&p, CS35_TEST_KEY, 0xaau);
    w(&p, 0x2084u, 0x000f1aa3u);
    w(&p, CS35_TEST_KEY, 0xccu);
    w(&p, CS35_TEST_KEY, 0x33u);
    d(&p, 2);
    w(&p, CS35_GLOBAL_ENABLES, 0);
    u(&p, CS35_ASP_ENABLES1, 1u << 16, 0);
    return p.n;
}

unsigned cs35_status_program(Cs35Step *out)
{
    P p = {out, 0};
    r(&p, CS35_IRQ1_EINT_1);
    r(&p, CS35_IRQ1_EINT_2);
    w(&p, CS35_IRQ1_EINT_1, 0xffffffffu);
    w(&p, CS35_IRQ1_EINT_2, 0xffffffffu);
    return p.n;
}

void cs35_run_start(Cs35Run *r, const Cs35Step *steps, unsigned count)
{
    r->steps = steps; r->count = count; r->index = 0; r->phase = 0; r->read_count = 0; r->pending = 0;
    for (unsigned i = 0; i < 4; ++i) r->reads[i] = 0;
}

static void be32(uint8_t *b, uint32_t v) {b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v;}

int cs35_run_next(Cs35Run *r, Cs35Action *a)
{
    a->length = a->read_length = a->delay_ms = 0;
    if (r->index >= r->count) return Cs35Finished;
    const Cs35Step *s = &r->steps[r->index];
    if (r->phase == 4) {   /* the write half of a read-modify-write */
        be32(a->bytes, s->reg); be32(a->bytes + 4, r->pending); a->length = 8;
        r->phase = 2;
        return Cs35Transfer;
    }
    switch (s->op) {
    case Cs35DelayMs:
        a->delay_ms = s->value;
        r->index++;
        return Cs35Wait;
    case Cs35Write:
        be32(a->bytes, s->reg); be32(a->bytes + 4, s->value); a->length = 8;
        r->phase = 2;
        return Cs35Transfer;
    case Cs35Update:
    case Cs35Read:
        be32(a->bytes, s->reg); a->length = 4; a->read_length = 4;
        r->phase = s->op == Cs35Update ? 1 : 3;
        return Cs35Transfer;
    default:
        r->index = r->count;
        return Cs35Finished;
    }
}

void cs35_run_result(Cs35Run *r, uint32_t value)
{
    if (r->index >= r->count) return;
    const Cs35Step *s = &r->steps[r->index];
    if (r->phase == 1) {
        /* The read half of a read-modify-write: the write half is the next transfer, unless the bits are already set. */
        r->pending = (value & ~s->mask) | s->value;
        if (r->pending == value) {r->phase = 0; r->index++;} else r->phase = 4;
        return;
    }
    if (r->phase == 3 && r->read_count < 4) r->reads[r->read_count++] = value;
    r->phase = 0;
    r->index++;
}
