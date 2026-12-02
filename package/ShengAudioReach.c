/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengAudioReach.h"
#include "ShengGpr.h"

#define PARAM_HEADER 16u
#define CMD_HEADER 16u
#define PARAM_SG_CONFIG 0x08001001u
#define PARAM_CONTAINER_CONFIG 0x08001000u
#define PARAM_MODULE_LIST 0x08001002u
#define PARAM_MODULE_PROP 0x08001003u
#define PARAM_MODULE_CONN 0x08001004u
#define PARAM_SG_LIST 0x08001005u
#define PROP_SG_PERF 0x0800100Eu
#define PROP_SG_DIRECTION 0x0800100Fu
#define PROP_SG_SCENARIO 0x08001010u
#define PROP_CONT_CAPS 0x08001011u
#define PROP_CONT_POS 0x08001012u
#define PROP_CONT_STACK 0x08001013u
#define PROP_CONT_DOMAIN 0x08001014u
#define PROP_PORT_INFO 0x08001015u
#define PARAM_I2S_INTF 0x08001019u
#define PARAM_HW_EP_MF 0x08001017u
#define PARAM_FRAME_SIZE_FACTOR 0x08001018u
#define PARAM_PCM_OUTPUT 0x08001008u
#define PARAM_MEDIA_FORMAT 0x0800100Cu
#define PARAM_CODEC_DMA_INTF 0x08001063u
#define PARAM_HW_EP_POWER_MODE 0x08001176u
#define CONTAINER_GC 0x0B001001u
#define MEDIA_PCM 0x09001000u
#define PERF_LOW_LATENCY 2u
#define DIR_TX 1u
#define DIR_RX 2u
#define SCENARIO_PLAYBACK 1u
#define SCENARIO_RECORD 2u
#define POS_STREAM 1u
#define POS_GLOBAL_DEV 4u
#define DOMAIN_ADSP 2u
#define STACK 8192u
#define OUT_PORT 1u
#define IN_PORT 2u
#define LPAIF 0u
#define LPAIF_RXTX 1u
#define I2S_SECONDARY 1u
#define I2S_SD1 2u
#define WS_INTERNAL 1u
#define CODEC_TX3 4u
#define INTERLEAVED 1u
#define DEINTERLEAVED_UNPACKED 3u

typedef struct {uint8_t *p; uint32_t n, cap; int bad;} W;

static void put8(W *w, uint32_t v) {if (w->n + 1 > w->cap) {w->bad = 1; return;} w->p[w->n++] = (uint8_t)v;}
static void put16(W *w, uint32_t v) {put8(w, v); put8(w, v >> 8);}
static void put32(W *w, uint32_t v) {put16(w, v); put16(w, v >> 16);}
static void pad_to(W *w, uint32_t end) {while (!w->bad && w->n < end) put8(w, 0);}
static uint32_t align8(uint32_t v) {return (v + 7u) & ~7u;}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void set32(W *w, uint32_t at, uint32_t v) {if (at + 4 <= w->n) {w->p[at] = (uint8_t)v; w->p[at + 1] = (uint8_t)(v >> 8); w->p[at + 2] = (uint8_t)(v >> 16); w->p[at + 3] = (uint8_t)(v >> 24);}}

/* GPR header with the packet size patched in at the end (finish). */
static void begin(W *w, uint8_t *out, uint32_t capacity, uint32_t port, uint32_t dst, uint32_t token, uint32_t opcode)
{
    w->p = out; w->n = 0; w->cap = capacity < GPR_MAX_PACKET ? capacity : GPR_MAX_PACKET; w->bad = 0;
    put32(w, 0); put32(w, GPR_DOMAIN_ADSP | GPR_DOMAIN_APPS << 8); put32(w, port); put32(w, dst); put32(w, token); put32(w, opcode);
}
static uint32_t finish(W *w)
{
    if (w->bad) return 0;
    set32(w, 0, (GPR_VERSION & 0xfu) | (GPR_HEADER_BYTES / 4) << 4 | w->n << 8);
    return w->n;
}
/* The APM command header: in-band payload of the given size follows. */
static void cmd_header(W *w, uint32_t payload) {put32(w, 0); put32(w, 0); put32(w, 0); put32(w, payload);}
static uint32_t cmd_payload_start(W *w) {uint32_t at = w->n; cmd_header(w, 0); return at;}
static void cmd_payload_end(W *w, uint32_t at) {set32(w, at + 12, w->n - at - CMD_HEADER);}
uint32_t ar_oob_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                        uint32_t opcode, uint64_t address, uint32_t handle, uint32_t bytes)
{
    if (!out || !port || !token || !handle || !address || (address & 7u) || !bytes ||
        (bytes & 7u) || address > UINT64_MAX - bytes ||
        (opcode != AR_OP_GRAPH_OPEN && opcode != AR_OP_SET_CFG)) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, opcode);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32));
    put32(&w, handle); put32(&w, bytes);
    return finish(&w);
}
/* One parameter block: header, body written by the caller, then padding to 8 bytes; param_size counts body and padding. */
static uint32_t param_begin(W *w, uint32_t iid, uint32_t id) {uint32_t at = w->n; put32(w, iid); put32(w, id); put32(w, 0); put32(w, 0); return at;}
static void param_end(W *w, uint32_t at) {pad_to(w, at + align8(w->n - at)); set32(w, at + 8, w->n - at - PARAM_HEADER);}

typedef struct {uint32_t id, perf, direction, scenario;} Sg;
typedef struct {uint32_t id, position;} Container;
typedef struct {uint32_t module, iid, inputs, outputs;} Module;
typedef struct {uint32_t from, to;} Link;

/* One subgraph with one container (all the board topology uses). */
static uint32_t graph_open(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const Sg *sg, const Container *c,
                           const Module *m, unsigned modules, const Link *l, unsigned links)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_GRAPH_OPEN);
    const uint32_t cmd = cmd_payload_start(&w);
    uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_CONFIG);
    put32(&w, 1);
    put32(&w, sg->id); put32(&w, 3);
    put32(&w, PROP_SG_PERF); put32(&w, 4); put32(&w, sg->perf);
    put32(&w, PROP_SG_DIRECTION); put32(&w, 4); put32(&w, sg->direction);
    put32(&w, PROP_SG_SCENARIO); put32(&w, 4); put32(&w, sg->scenario);
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_CONTAINER_CONFIG);
    put32(&w, 1);
    put32(&w, c->id); put32(&w, 4);
    put32(&w, PROP_CONT_CAPS); put32(&w, 8); put32(&w, 1); put32(&w, CONTAINER_GC);
    put32(&w, PROP_CONT_POS); put32(&w, 4); put32(&w, c->position);
    put32(&w, PROP_CONT_STACK); put32(&w, 4); put32(&w, STACK);
    put32(&w, PROP_CONT_DOMAIN); put32(&w, 4); put32(&w, DOMAIN_ADSP);
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_LIST);
    put32(&w, 1);
    put32(&w, sg->id); put32(&w, c->id); put32(&w, modules);
    for (unsigned i = 0; i < modules; ++i) {put32(&w, m[i].module); put32(&w, m[i].iid);}
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_PROP);
    put32(&w, modules);
    for (unsigned i = 0; i < modules; ++i) {
        put32(&w, m[i].iid); put32(&w, 1); put32(&w, PROP_PORT_INFO); put32(&w, 8); put32(&w, m[i].inputs); put32(&w, m[i].outputs);
    }
    param_end(&w, at);
    at = param_begin(&w, AR_APM_IID, PARAM_MODULE_CONN);
    put32(&w, links);
    for (unsigned i = 0; i < links; ++i) {put32(&w, l[i].from); put32(&w, OUT_PORT); put32(&w, l[i].to); put32(&w, IN_PORT);}
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_open_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_SPEAKER, PERF_LOW_LATENCY, DIR_TX, SCENARIO_PLAYBACK};
    static const Container c = {AR_SG_SPEAKER, POS_STREAM};
    static const Module m[] = {{AR_MOD_I2S_SINK, AR_IID_SPEAKER_I2S, 1, 0}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 1, 0, 0);
}

uint32_t ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_PLAY, PERF_LOW_LATENCY, DIR_RX, SCENARIO_PLAYBACK};
    static const Container c = {AR_SG_PLAY, POS_STREAM};
    static const Module m[] = {{AR_MOD_WR_SHMEM, AR_IID_PLAY_SHMEM, 0, 1}, {AR_MOD_PCM_DEC, AR_IID_PLAY_DEC, 1, 1},
                               {AR_MOD_PCM_CNV, AR_IID_PLAY_CNV, 1, 1}};
    static const Link l[] = {{AR_IID_PLAY_SHMEM, AR_IID_PLAY_DEC}, {AR_IID_PLAY_DEC, AR_IID_PLAY_CNV}, {AR_IID_PLAY_CNV, AR_IID_SPEAKER_I2S}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 3, l, 3);
}

uint32_t ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_MIC, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_MIC, POS_GLOBAL_DEV};
    static const Module m[] = {{AR_MOD_CODEC_DMA_SOURCE, AR_IID_MIC_DMA, 0, 1}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 1, 0, 0);
}

uint32_t ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const Sg sg = {AR_SG_CAPTURE, PERF_LOW_LATENCY, DIR_TX, SCENARIO_RECORD};
    static const Container c = {AR_SG_CAPTURE, POS_GLOBAL_DEV};
    static const Module m[] = {{AR_MOD_PCM_CNV, AR_IID_CAP_CNV, 1, 1}, {AR_MOD_PCM_ENC, AR_IID_CAP_ENC, 1, 1},
                               {AR_MOD_RD_SHMEM, AR_IID_CAP_SHMEM, 1, 0}};
    static const Link l[] = {{AR_IID_MIC_DMA, AR_IID_CAP_CNV}, {AR_IID_CAP_CNV, AR_IID_CAP_ENC}, {AR_IID_CAP_ENC, AR_IID_CAP_SHMEM}};
    return graph_open(out, capacity, port, token, &sg, &c, m, 3, l, 3);
}

static void hw_ep_mf(W *w, uint32_t iid, const ArFormat *f)
{
    const uint32_t at = param_begin(w, iid, PARAM_HW_EP_MF);
    put32(w, f->rate); put16(w, f->bits); put16(w, f->channels); put32(w, 1);
    param_end(w, at);
}
static void frame_size_factor(W *w, uint32_t iid)
{
    const uint32_t at = param_begin(w, iid, PARAM_FRAME_SIZE_FACTOR);
    put32(w, 1);
    param_end(w, at);
}
static void channel_map(W *w, unsigned channels) {for (unsigned i = 0; i < channels; ++i) put8(w, i + 1);}   /* FL = 1, FR = 2 */

uint32_t ar_config_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_IID_SPEAKER_I2S, PARAM_I2S_INTF);
    put32(&w, LPAIF); put32(&w, I2S_SECONDARY); put16(&w, I2S_SD1); put16(&w, WS_INTERNAL);
    param_end(&w, at);
    hw_ep_mf(&w, AR_IID_SPEAKER_I2S, f);
    frame_size_factor(&w, AR_IID_SPEAKER_I2S);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f, uint32_t channel_mask)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    hw_ep_mf(&w, AR_IID_MIC_DMA, f);
    frame_size_factor(&w, AR_IID_MIC_DMA);
    uint32_t at = param_begin(&w, AR_IID_MIC_DMA, PARAM_CODEC_DMA_INTF);
    put32(&w, LPAIF_RXTX); put32(&w, CODEC_TX3); put32(&w, channel_mask);
    param_end(&w, at);
    at = param_begin(&w, AR_IID_MIC_DMA, PARAM_HW_EP_POWER_MODE);
    put32(&w, 0);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* PCM output format of a decoder, converter or encoder. */
static void pcm_output(W *w, uint32_t iid, const ArFormat *f, uint32_t interleaving)
{
    const uint32_t at = param_begin(w, iid, PARAM_PCM_OUTPUT);
    put32(w, 1); put32(w, MEDIA_PCM); put32(w, (16u + f->channels + 3u) & ~3u);
    put16(w, f->bits); put16(w, 1); put16(w, f->bits); put16(w, f->bits - 1u); put16(w, 1); put16(w, interleaving); put16(w, 0);
    put16(w, f->channels);
    channel_map(w, f->channels);
    param_end(w, at);
}

uint32_t ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{return ar_config_playback_stream_ids(out, capacity, port, token, AR_IID_PLAY_DEC, AR_IID_PLAY_CNV, f);}
uint32_t ar_config_playback_stream_ids(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                                     uint32_t decoder, uint32_t converter, const ArFormat *f)
{
    if (!out || !port || !token || decoder <= 3 || converter <= 3 || decoder == converter ||
        !f || !f->rate || f->bits != 16 || !f->channels || f->channels > 2) return 0;
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    pcm_output(&w, decoder, f, INTERLEAVED);
    pcm_output(&w, converter, f, DEINTERLEAVED_UNPACKED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    pcm_output(&w, AR_IID_CAP_CNV, f, INTERLEAVED);
    pcm_output(&w, AR_IID_CAP_ENC, f, INTERLEAVED);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* The input media format of the playback shared memory endpoint, sent to the endpoint itself. */
uint32_t ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f)
{return ar_config_playback_shmem_id(out, capacity, port, token, AR_IID_PLAY_SHMEM, f);}
uint32_t ar_config_playback_shmem_id(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t endpoint, const ArFormat *f)
{
    if (!out || !port || !token || endpoint <= 3 || !f || !f->rate || f->bits != 16 || !f->channels || f->channels > 2) return 0;
    W w;
    begin(&w, out, capacity, port, endpoint, token, AR_OP_SET_CFG);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, endpoint, PARAM_MEDIA_FORMAT);
    const uint32_t body = align8(12u + 16u + f->channels);
    put32(&w, 1); put32(&w, MEDIA_PCM); put32(&w, body + PARAM_HEADER - 12u);
    put32(&w, f->rate); put16(&w, f->bits); put16(&w, 1); put16(&w, f->bits); put16(&w, f->bits - 1u); put16(&w, 1);
    put16(&w, f->channels);
    channel_map(&w, f->channels);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg)
{
    return ar_graph_command_list(out, capacity, port, token, opcode, &sg, 1);
}

uint32_t ar_graph_command_list(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                               uint32_t opcode, const uint32_t *subgraphs, uint32_t count)
{
    if (!out || !port || !token || !subgraphs || !count || count > 32 ||
        (opcode != AR_OP_GRAPH_PREPARE && opcode != AR_OP_GRAPH_START &&
         opcode != AR_OP_GRAPH_STOP && opcode != AR_OP_GRAPH_CLOSE)) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!subgraphs[i]) return 0;
        for (uint32_t j = 0; j < i; ++j) if (subgraphs[j] == subgraphs[i]) return 0;
    }
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, opcode);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_APM_IID, PARAM_SG_LIST);
    put32(&w, count);
    for (uint32_t i = 0; i < count; ++i) put32(&w, subgraphs[i]);
    param_end(&w, at);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* As the DSP's own client builds it: the region follows the GPR header directly; the command header space trails the packet. */
uint32_t ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_MAP);
    put16(&w, 3); put16(&w, 1); put32(&w, 0);                      /* shared 8-byte-aligned 4 KiB pool, one region, no flags */
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, (bytes + 4095u) & ~4095u);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_unmap(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t handle)
{
    W w;
    begin(&w, out, capacity, port, AR_APM_IID, token, AR_OP_MEM_UNMAP);
    put32(&w, handle);
    pad_to(&w, w.n + CMD_HEADER);
    return finish(&w);
}

uint32_t ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{return ar_write_endpoint(out, capacity, port, token, AR_IID_PLAY_SHMEM, address, handle, bytes);}
uint32_t ar_write_endpoint(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t endpoint,
                           uint64_t address, uint32_t handle, uint32_t bytes)
{
    if (!out || !port || !token || endpoint <= 3 || !address || (address & 7u) || !handle || !bytes ||
        address > UINT64_MAX - bytes) return 0;
    W w;
    begin(&w, out, capacity, port, endpoint, token, AR_OP_WRITE);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0);                      /* no time stamp, no flags */
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);         /* no metadata */
    return finish(&w);
}

uint32_t ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    W w;
    begin(&w, out, capacity, port, AR_IID_CAP_SHMEM, token, AR_OP_READ);
    put32(&w, (uint32_t)address); put32(&w, (uint32_t)(address >> 32)); put32(&w, handle); put32(&w, bytes);
    put32(&w, 0); put32(&w, 0); put32(&w, 0); put32(&w, 0);
    return finish(&w);
}

uint32_t ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz)
{
    return ar_prm_clock_attr(out, capacity, port, token, clock_id, hz, 1);
}

uint32_t ar_prm_clock_attr(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, hz ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x0800102Cu);    /* audio hardware clock */
    put32(&w, 1); put32(&w, clock_id);
    if (hz) {put32(&w, hz); put32(&w, attribute); put32(&w, 0);}    /* frequency, attribute (1 "couple no"), default root */
    set32(&w, at + 8, w.n - at - PARAM_HEADER);                      /* exact size: the reference client does not pad these */
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

uint32_t ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable)
{
    W w;
    begin(&w, out, capacity, port, AR_PRM_IID, token, enable ? AR_OP_PRM_REQUEST : AR_OP_PRM_RELEASE);
    const uint32_t cmd = cmd_payload_start(&w);
    const uint32_t at = param_begin(&w, AR_PRM_IID, 0x08001032u);    /* hardware core */
    put32(&w, block);
    set32(&w, at + 8, w.n - at - PARAM_HEADER);
    cmd_payload_end(&w, cmd);
    return finish(&w);
}

/* Generic configuration uses the exact param_size and separate padding, per apm_api.h at
 * AudioReach/audioreach-engine d416046c2acc858400adcc605b86954c63c34cae. Keep the
 * historical board builders above byte-compatible. All new requests are in-band, one intent. */
static uint32_t config(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t dst,
                       const ArParam *params, uint32_t count, uint32_t opcode)
{
    if (!out || !params || !count || count > AR_MAX_PARAMS || !dst) return 0;
    uint32_t size = GPR_HEADER_BYTES + CMD_HEADER;
    for (uint32_t i = 0; i < count; ++i) {
        const ArParam *p = &params[i];
        if (!p->module_instance_id || !p->param_id || !p->payload_bytes ||
            p->payload_bytes > GPR_MAX_PACKET - GPR_HEADER_BYTES - CMD_HEADER - PARAM_HEADER ||
            (opcode == AR_OP_SET_CFG && !p->payload)) return 0;
        const uint32_t block = PARAM_HEADER + align8(p->payload_bytes);
        if (block > GPR_MAX_PACKET - size) return 0;
        size += block;
    }
    if (size > capacity) return 0;
    W w;
    begin(&w, out, capacity, port, dst, token, opcode);
    cmd_header(&w, size - GPR_HEADER_BYTES - CMD_HEADER);
    for (uint32_t i = 0; i < count; ++i) {
        const ArParam *p = &params[i];
        uint32_t at = param_begin(&w, p->module_instance_id, p->param_id);
        for (uint32_t j = 0; j < p->payload_bytes; ++j) put8(&w, p->payload ? p->payload[j] : 0);
        set32(&w, at + 8, p->payload_bytes);
        pad_to(&w, at + PARAM_HEADER + align8(p->payload_bytes));
    }
    return finish(&w);
}

uint32_t ar_set_cfg(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t dst,
                    const ArParam *params, uint32_t count)
{
    return config(out, capacity, port, token, dst, params, count, AR_OP_SET_CFG);
}

uint32_t ar_get_cfg(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t dst,
                    const ArParam *params, uint32_t count)
{
    return config(out, capacity, port, token, dst, params, count, AR_OP_GET_CFG);
}

uint32_t ar_amdb_module_version(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t module_id)
{
    /* amdb_api.h and amdb_cmd_handler.c at the same commit: AMDB registers port 3 and
     * accepts GET_CFG directly. 8-byte domain/count + one 32-byte version record. */
    if (!module_id) return 0;
    uint8_t body[40];
    W w = {body, 0, sizeof body, 0};
    put32(&w, GPR_DOMAIN_ADSP); put32(&w, 1); put32(&w, module_id);
    pad_to(&w, sizeof body);
    const ArParam p = {AR_AMDB_IID, AR_PARAM_MODULE_VERSION_INFO, sizeof body, body};
    return ar_get_cfg(out, capacity, port, token, AR_AMDB_IID, &p, 1);
}

/* RSP_GET_CFG: status followed immediately by parameter blocks; no command header.
 * Alignment is relative to each parameter block, not to the preceding 4-byte status.
 * The API allows the final alignment bytes to be omitted. Padding content is unspecified. */
static int parse_get_cfg(ArAnswer *a)
{
    if (a->payload_bytes < 4) return ArBad;
    a->status = le32(a->payload);
    a->result_opcode = AR_OP_GET_CFG;
    uint32_t at = 4;
    while (at < a->payload_bytes) {
        if (a->param_count == AR_MAX_PARAMS || a->payload_bytes - at < PARAM_HEADER) return ArBad;
        const uint8_t *d = a->payload + at;
        const uint32_t bytes = le32(d + 8);
        const uint32_t remaining = a->payload_bytes - at - PARAM_HEADER;
        /* An errored PID can return no body; a successful one must contain its data. */
        if (bytes > remaining || (!bytes && !le32(d + 12))) return ArBad;
        ArParamResult *p = &a->params[a->param_count++];
        *p = (ArParamResult){le32(d), le32(d + 4), bytes, le32(d + 12), at + PARAM_HEADER};
        if (!p->module_instance_id || !p->param_id) return ArBad;
        at += PARAM_HEADER + bytes;
        if (at == a->payload_bytes) break;
        const uint32_t padding = align8(bytes) - bytes;
        if (padding > a->payload_bytes - at) return ArBad;
        at += padding;
    }
    /* Empty successful responses belong to OOB mode, which these builders never use. */
    if (!a->param_count && !a->status) return ArBad;
    return ArGetCfg;
}

static int parse_answer(const uint8_t *in, uint32_t length, ArAnswer *a)
{
    GprPacket p;
    for (unsigned i = 0; i < sizeof *a; ++i) ((uint8_t *)a)[i] = 0;
    if (gpr_decode(in, length, &p) != GprOk || p.payload_bytes > AR_MAX_PAYLOAD) return ArBad;
    a->opcode = p.opcode; a->token = p.token; a->src_port = p.src_port;
    a->src_domain = p.src_domain; a->dst_domain = p.dst_domain; a->dst_port = p.dst_port;
    a->payload_bytes = p.payload_bytes;
    for (uint32_t i = 0; i < p.payload_bytes; ++i) a->payload[i] = p.payload[i];
    const uint8_t *d = a->payload;
    switch (p.opcode) {
    case AR_OP_GET_CFG_DONE:
        return parse_get_cfg(a);
    case GPR_OP_BASIC_RESULT:
        if (p.payload_bytes != 8) return ArBad;
        a->result_opcode = le32(d); a->status = le32(d + 4);
        return ArBasicResult;
    case AR_OP_PRM_REQUEST_DONE:
    case AR_OP_PRM_RELEASE_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d + (p.payload_bytes >= 8 ? 4 : 0));
        return ArPrmDone;
    case GPR_OP_APM_SPF_STATE:
        if (p.payload_bytes < 4) return ArBad;
        a->status = le32(d);
        return ArFrameworkState;
    case AR_OP_MEM_MAP_DONE:
        if (p.payload_bytes < 4) return ArBad;
        a->handle = le32(d);
        return ArMapped;
    case AR_OP_WRITE_DONE:
        if (p.payload_bytes < 16) return ArBad;
        a->address = le32(d) | (uint64_t)le32(d + 4) << 32; a->handle = le32(d + 8); a->status = le32(d + 12);
        return ArWriteDone;
    case AR_OP_READ_DONE:
        if (p.payload_bytes < 20) return ArBad;
        a->status = le32(d); a->address = le32(d + 4) | (uint64_t)le32(d + 8) << 32; a->handle = le32(d + 12); a->data_bytes = le32(d + 16);
        /* RD_SH_MEM_EP_DATA_BUFFER_DONE_V2: d+20/d+24 are timestamp_lsw/msw, not byte offset; PCM starts at buffer offset 0. */
        a->offset = 0;
        return ArReadDone;
    default:
        return ArUnknown;
    }
}

int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a)
{
    if (!a) return ArBad;
    const int kind = parse_answer(in, length, a);
    a->kind = kind;
    return kind;
}

int ar_answer_matches(const GprCommand *c, const ArAnswer *a)
{
    if (!a || a->kind <= ArUnknown || a->kind > ArGetCfg || a->payload_bytes > AR_MAX_PAYLOAD) return GprUnmatched;
    /* Check the parsed kind as well as the opcode, so unknown asynchronous events cannot complete a command. */
    uint32_t opcode;
    switch (a->kind) {
    case ArBasicResult: opcode = GPR_OP_BASIC_RESULT; break;
    case ArMapped: opcode = AR_OP_MEM_MAP_DONE; break;
    case ArWriteDone: opcode = AR_OP_WRITE_DONE; break;
    case ArReadDone: opcode = AR_OP_READ_DONE; break;
    case ArFrameworkState: opcode = GPR_OP_APM_SPF_STATE; break;
    case ArGetCfg: opcode = AR_OP_GET_CFG_DONE; break;
    case ArPrmDone:
        if (a->opcode != AR_OP_PRM_REQUEST_DONE && a->opcode != AR_OP_PRM_RELEASE_DONE) return GprUnmatched;
        opcode = a->opcode; break;
    default: return GprUnmatched;
    }
    if (a->opcode != opcode) return GprUnmatched;
    const GprPacket p = {.src_domain = a->src_domain, .dst_domain = a->dst_domain,
                         .src_port = a->src_port, .dst_port = a->dst_port, .token = a->token,
                         .opcode = a->opcode, .payload = a->payload, .payload_bytes = a->payload_bytes};
    return gpr_command_matches(c, &p);
}

int ar_amdb_version_result(const ArAnswer *a, uint32_t expected_mid, ArModuleVersion *v)
{
    if (!v) return ArModuleQueryBad;
    *v = (ArModuleVersion){0};
    if (!a || !expected_mid || a->kind != ArGetCfg || a->opcode != AR_OP_GET_CFG_DONE ||
        a->src_port != AR_AMDB_IID || a->src_domain != GPR_DOMAIN_ADSP || a->dst_domain != GPR_DOMAIN_APPS ||
        a->payload_bytes < 4 || a->payload_bytes > AR_MAX_PAYLOAD || a->status != le32(a->payload)) return ArModuleQueryBad;
    /* Publish only after validating the entire available structure. An error status does not
     * excuse a bad MID, truncated record, or inconsistent parsed metadata. */
    ArModuleVersion result = {0};
    result.response_status = a->status;
    result.response_valid = 1;
    if (!a->param_count) {
        if (a->payload_bytes != 4 || !a->status) return ArModuleQueryBad;
        *v = result;
        return ArModuleQueryFailed;
    }
    if (a->param_count != 1 || a->payload_bytes < 4 + PARAM_HEADER) return ArModuleQueryBad;
    const ArParamResult *p = &a->params[0];
    const uint8_t *header = a->payload + 4;
    if (p->module_instance_id != AR_AMDB_IID || p->param_id != AR_PARAM_MODULE_VERSION_INFO ||
        p->payload_offset != 4 + PARAM_HEADER || p->module_instance_id != le32(header) ||
        p->param_id != le32(header + 4) || p->payload_bytes != le32(header + 8) ||
        p->error_code != le32(header + 12) || p->payload_bytes != a->payload_bytes - 4 - PARAM_HEADER) return ArModuleQueryBad;
    result.parameter_error = p->error_code;
    result.parameter_valid = 1;
    if (!p->payload_bytes) {
        if (!p->error_code) return ArModuleQueryBad;
        *v = result;
        return ArModuleQueryFailed;
    }
    if (p->payload_bytes != 40) return ArModuleQueryBad;
    const uint8_t *d = a->payload + p->payload_offset;
    if (le32(d) != GPR_DOMAIN_ADSP || le32(d + 4) != 1 || le32(d + 8) != expected_mid || le32(d + 16) > 1) return ArModuleQueryBad;
    result.proc_domain = le32(d); result.module_id = le32(d + 8); result.error_code = le32(d + 12);
    result.is_present = le32(d + 16); result.major = le32(d + 20); result.minor = le32(d + 24);
    for (uint32_t i = 0; i < 6; ++i) result.build_ts[i] = (uint16_t)(d[28 + i * 2] | (uint16_t)d[29 + i * 2] << 8);
    result.module_valid = 1;
    *v = result;
    if (result.response_status || result.parameter_error || result.error_code) return ArModuleQueryFailed;
    return result.is_present ? ArModulePresent : ArModuleAbsent;
}
