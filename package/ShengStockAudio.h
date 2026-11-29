/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Build-time stock inputs. Definitions contain no proprietary bytes; generated
 * objects live in the official board build output. Presence is not qualification. */
#ifndef SHENG_STOCK_AUDIO_H
#define SHENG_STOCK_AUDIO_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {const uint8_t *data; uint32_t bytes;} ArStockBytes;
typedef struct {uint32_t reg, bytes; const uint8_t *data;} Cs35FirmwareSegment;
typedef struct {
    uint32_t kind, offset, algorithm, version, bytes;
    const uint8_t *data;
} Cs35Coefficient;
typedef struct {
    uint32_t algorithm, kind, words, bytes;
    const char *name;
} Cs35Control;
typedef struct {
    const Cs35Coefficient *coefficients; uint32_t count;
    uint32_t rx1, rx2, gain;
    uint32_t tx_sources[4], tx_slots[4], tx_mask, noise_gate, dre;
} Cs35StockAmp;
typedef struct {
    uint32_t available;
    ArStockBytes graph, calibration, enable;
    const uint32_t *subgraphs; uint32_t subgraph_count, dap_iid, write_iid, decoder_iid, converter_iid;
    const Cs35FirmwareSegment *firmware; uint32_t firmware_count;
    const Cs35Control *controls; uint32_t control_count;
    Cs35StockAmp amps[6];
} ShengStockAudio;
extern const ShengStockAudio native_stock_audio;
#ifdef __cplusplus
}
#endif
#endif
