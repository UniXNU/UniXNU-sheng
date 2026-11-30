/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The audio DSP's graph manager (APM) commands for the sheng speaker and microphone paths, as GPR packets. Two graphs per direction:
 * a device graph that owns the hardware endpoint and a stream graph that owns the shared memory endpoint; the stream graph's open
 * carries the connection into the device graph. Instance numbers follow the board topology (device subgraph 0x4005 for the secondary
 * MI2S speakers, 0x4007 for codec DMA TX3, stream subgraphs 0x4001 playback and 0x4003 capture). Each packet stays within one GLINK
 * intent (GPR_MAX_PACKET). Pure encoding: no I/O, no waits. */
#ifndef SHENG_AUDIOREACH_H
#define SHENG_AUDIOREACH_H
#include <stdint.h>
#include "ShengGpr.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AR_APM_IID 1u
#define AR_OP_GRAPH_OPEN 0x01001000u
#define AR_OP_GRAPH_PREPARE 0x01001001u
#define AR_OP_GRAPH_START 0x01001002u
#define AR_OP_GRAPH_STOP 0x01001003u
#define AR_OP_GRAPH_CLOSE 0x01001004u
#define AR_OP_SET_CFG 0x01001006u
#define AR_OP_GET_CFG 0x01001007u
#define AR_OP_GET_CFG_DONE 0x02001000u
#define AR_AMDB_IID 3u
#define AR_PARAM_MODULE_VERSION_INFO 0x080013D6u
#define AR_MAX_PARAMS 16u
#define AR_MAX_PAYLOAD (GPR_MAX_PACKET - GPR_HEADER_BYTES)
#define AR_OP_MEM_MAP 0x0100100Cu
#define AR_OP_MEM_UNMAP 0x0100100Du
#define AR_OP_MEM_MAP_DONE 0x02001001u          /* payload {handle} */
#define AR_OP_WRITE 0x0400100Au                 /* DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2 */
#define AR_OP_WRITE_DONE 0x05001004u
#define AR_OP_READ 0x0400100Bu                  /* DATA_CMD_RD_SH_MEM_EP_DATA_BUFFER_V2 */
#define AR_OP_READ_DONE 0x05001005u
#define AR_OP_EOS_RENDERED 0x05001001u

/* Module ids and the instance ids the board topology gives them. */
#define AR_MOD_WR_SHMEM 0x07001000u
#define AR_MOD_RD_SHMEM 0x07001001u
#define AR_MOD_PCM_CNV 0x07001003u
#define AR_MOD_PCM_ENC 0x07001004u
#define AR_MOD_PCM_DEC 0x07001005u
#define AR_MOD_I2S_SINK 0x0700100Au
#define AR_MOD_CODEC_DMA_SOURCE 0x07001024u

#define AR_SG_PLAY 0x4001u
#define AR_SG_SPEAKER 0x4005u
#define AR_SG_CAPTURE 0x4e03u
#define AR_SG_MIC 0x4e07u
#define AR_IID_PLAY_SHMEM 0x6001u
#define AR_IID_PLAY_DEC 0x6002u
#define AR_IID_PLAY_CNV 0x6003u
#define AR_IID_SPEAKER_I2S 0x6051u
#define AR_IID_MIC_DMA 0x6070u
#define AR_IID_CAP_CNV 0x6022u
#define AR_IID_CAP_ENC 0x6023u
#define AR_IID_CAP_SHMEM 0x6024u

typedef struct {
    uint32_t rate;           /* Hz */
    uint16_t bits;           /* 16 */
    uint16_t channels;       /* 1 or 2 */
} ArFormat;

/* Each builder writes one complete GPR packet into out (capacity bytes) and returns its size, or 0 when it does not fit.
 * port: the GPR port the answers come back to; token: echoed in the answer. */
uint32_t ar_open_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t ar_config_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);
uint32_t ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);
uint32_t ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);
/* Stream identities of a selected stock graph, independent of its downstream
 * hardware format. These configure the CoreAudio PCM boundary only. */
uint32_t ar_config_playback_stream_ids(uint8_t *, uint32_t, uint32_t port, uint32_t token,
                                     uint32_t decoder, uint32_t converter, const ArFormat *);
uint32_t ar_config_playback_shmem_id(uint8_t *, uint32_t, uint32_t port, uint32_t token, uint32_t endpoint, const ArFormat *);
uint32_t ar_write_endpoint(uint8_t *, uint32_t, uint32_t port, uint32_t token, uint32_t endpoint,
                           uint64_t address, uint32_t handle, uint32_t bytes);
uint32_t ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* channel_mask: codec DMA channels in use (bit 0 first channel). */
uint32_t ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f, uint32_t channel_mask);
uint32_t ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const ArFormat *f);
/* opcode: AR_OP_GRAPH_PREPARE, _START, _STOP or _CLOSE for the one subgraph sg. */
uint32_t ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg);
/* A connected stock route is prepared/started as one APM transaction so media
 * propagates across all its subgraphs. No partially configured SG is started. */
uint32_t ar_graph_command_list(uint8_t *, uint32_t, uint32_t port, uint32_t token,
                               uint32_t opcode, const uint32_t *subgraphs, uint32_t count);
/* Maps one physically contiguous region (rounded up to 4 KiB) for the DSP; the answer is AR_OP_MEM_MAP_DONE with the handle. */
uint32_t ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes);
uint32_t ar_unmap(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t handle);
/* One buffer for the playback shared memory endpoint; the answer is AR_OP_WRITE_DONE with the same token. */
uint32_t ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
/* One empty buffer for the capture shared memory endpoint; the answer is AR_OP_READ_DONE. */
uint32_t ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);

/* The DSP's power and resource manager (PRM, port 2): an LPASS clock at hz (0 releases it; attribute "couple no", default root), and
 * a hardware block vote (1 LPASS core macros, 2 digital codec). The answer is AR_OP_PRM_REQUEST_DONE / _RELEASE_DONE. */
#define AR_PRM_IID 2u
#define AR_OP_PRM_REQUEST 0x0100100Fu
#define AR_OP_PRM_RELEASE 0x01001010u
#define AR_OP_PRM_REQUEST_DONE 0x02001002u
#define AR_OP_PRM_RELEASE_DONE 0x02001003u
#define AR_CLK_TX_CORE_MCLK 0x30cu   /* PRM clock ids, not the device tree indices (57 was refused) */
#define AR_CLK_VA_CORE_MCLK 0x307u
#define AR_HW_MACRO 1u
#define AR_HW_DCODEC 2u
uint32_t ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz);
uint32_t ar_prm_clock_attr(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute);
uint32_t ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable);

/* Bounded in-band APM parameters. payload_bytes is the actual body size (nonzero),
 * excludes inter-parameter 8-byte padding. SET requires payload; GET accepts NULL for a zero-filled
 * result buffer, or caller-supplied query data occupying that entire buffer. dst_port is explicit:
 * APM (1), AMDB (3), or a known module instance. No module IDs are inferred here. */
typedef struct {
    uint32_t module_instance_id, param_id, payload_bytes;
    const uint8_t *payload;
} ArParam;
uint32_t ar_set_cfg(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t dst_port,
                    const ArParam *params, uint32_t count);
uint32_t ar_get_cfg(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t dst_port,
                    const ArParam *params, uint32_t count);
/* One APM payload in mapped shared memory. The caller owns and freezes the
 * entire range until a matched terminal reply, including on command timeout.
 * address is within the region represented by handle, aligned to 8 bytes. */
uint32_t ar_oob_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token,
                        uint32_t opcode, uint64_t address, uint32_t handle, uint32_t bytes);
/* One module in the local ADSP AMDB, using GET_CFG to port 3. No load or graph changes. */
uint32_t ar_amdb_module_version(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t module_id);

/* Answers own their bytes; parameter offsets index payload[], never the receive buffer. */
typedef struct {
    uint32_t module_instance_id, param_id, payload_bytes, error_code, payload_offset;
} ArParamResult;
typedef struct {
    uint32_t proc_domain, module_id, error_code, is_present, major, minor; /* error_code is the module error only */
    uint16_t build_ts[6];             /* year, month, day, hour, minute, second; zero means unknown */
    uint32_t response_status, parameter_error;
    uint32_t response_valid, parameter_valid, module_valid; /* validated structure levels, not version success */
} ArModuleVersion;
typedef struct {
    uint32_t opcode, token, src_port;
    uint32_t result_opcode, status;  /* basic result: the command and its status (0 success); framework state: 1 ready; PRM: status */
    uint32_t handle;                 /* AR_OP_MEM_MAP_DONE */
    uint64_t address;                /* write/read done: the buffer */
    uint32_t data_bytes, offset;     /* read done: bytes filled, starting offset bytes into the buffer */
    uint32_t src_domain, dst_domain, dst_port;
    int kind;
    uint32_t payload_bytes, param_count;
    uint8_t payload[AR_MAX_PAYLOAD];
    ArParamResult params[AR_MAX_PARAMS];
} ArAnswer;
enum {ArUnknown = 0, ArBasicResult = 1, ArMapped = 2, ArWriteDone = 3, ArReadDone = 4, ArFrameworkState = 5, ArPrmDone = 6,
      ArGetCfg = 7, ArBad = -1};
int ar_parse(const uint8_t *in, uint32_t length, ArAnswer *a);
/* Returns GprMatchedResponse / GprMatchedBasic or GprUnmatched; never accepts ArUnknown/ArBad.
 * Matching is not success. GET data requires ArGetCfg, status==0, and each parameter error_code==0. */
int ar_answer_matches(const GprCommand *c, const ArAnswer *a);
enum {ArModuleQueryBad = -2, ArModuleQueryFailed = -1, ArModuleAbsent = 0, ArModulePresent = 1};
/* Requires a matched response from the local ADSP AMDB. Validated levels are explicit:
 * response_valid: response_status is available; parameter_valid: the expected PID header is valid;
 * module_valid: a full body has the local domain, one record and the exact expected MID.
 * ArModuleQueryFailed preserves every available error and any validated module body, including
 * is_present. Only module_valid makes presence meaningful; only ArModuleAbsent confirms absence.
 * A nonzero response_status/parameter_error/error_code prevents version success. A present module
 * with unknown (0.0) version is still present. ArModuleQueryBad clears the entire output.
 * Status-only failures and empty errored PIDs have module_valid==0. */
int ar_amdb_version_result(const ArAnswer *a, uint32_t expected_mid, ArModuleVersion *v);

#ifdef __cplusplus
}
#endif
#endif
