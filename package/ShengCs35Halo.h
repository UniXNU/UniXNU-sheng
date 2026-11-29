/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_CS35_HALO_H
#define SHENG_CS35_HALO_H
#include "ShengStockAudio.h"
#ifdef __cplusplus
extern "C" {
#endif
#define CS35_HALO_MAX_ALGORITHMS 128u
#define CS35_HALO_TRANSFER_BYTES 128u
typedef struct {uint32_t id, version, xm, xm_words, ym, ym_words;} Cs35Algorithm;
typedef struct {Cs35Algorithm algorithms[CS35_HALO_MAX_ALGORITHMS+1]; uint32_t count;} Cs35Algorithms;
/* Raw register bytes are big endian; callback returns nonzero only once the
 * bounded transfer has completed. It must abort/drain failed I/O before return. */
typedef struct {
    void *context;
    int (*read)(void *, uint32_t reg, uint8_t *, uint32_t);
    int (*write)(void *, uint32_t reg, const uint8_t *, uint32_t);
    void (*delay_ms)(void *, uint32_t);
} Cs35HaloIo;
int cs35_halo_algorithms(const uint8_t *, uint32_t, Cs35Algorithms *);
int cs35_halo_read_algorithms(const Cs35HaloIo *, Cs35Algorithms *);
int cs35_halo_coefficient_register(const Cs35Algorithms *, const Cs35Coefficient *, uint32_t *);
int cs35_halo_control_register(const Cs35Algorithms *, const Cs35Control *, uint32_t *);
/* Preload only: core must be stopped and MEM_RDY asserted by its owner. On any
 * failure the owner must keep output muted and reset the amp before retrying.
 * This never starts HALO, selects PCM DSP source or enables any amplifier. */
int cs35_halo_preload(const Cs35HaloIo *, const ShengStockAudio *, unsigned amp, Cs35Algorithms *);
enum {Cs35HaloIdle, Cs35HaloRunning, Cs35HaloPlaying, Cs35HaloAudible, Cs35HaloPoisoned, Cs35HaloLoaded};
typedef struct {
    Cs35Algorithms algorithms;
    uint32_t halo, audio, error, allow_boot, ambient, balance, phase, tx_mask;
    uint32_t fault_reg, fault_value, fault_io, fault_phase;
    uint32_t fault_hw[24]; /* captured before shutdown */
} Cs35HaloRuntime;
/* Exclusive owner API. boot loads firmware and coefficients, resolves required
 * metadata controls and starts HALO while keeping PCM Zero/AMP_EN clear. play
 * issues the stock mailbox commands but stays muted. output is a separate
 * final step for the owner after every amp and the ADSP route is qualified.
 * Any I/O/state failure attempts all independent shutdown steps and poisons
 * this state. Only a confirmed physical reset permits zero-initialization. */
int cs35_halo_boot(const Cs35HaloIo *, const ShengStockAudio *, unsigned amp, Cs35HaloRuntime *);
/* Load while clocks may be absent; start only after ADSP has started TDM.
 * Splitting these keeps lengthy firmware I/O out of the live PCM queue. */
int cs35_halo_load(const Cs35HaloIo *, const ShengStockAudio *, unsigned amp, Cs35HaloRuntime *);
int cs35_halo_start(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_play(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_output(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_check(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_mute(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_pause(const Cs35HaloIo *, Cs35HaloRuntime *);
int cs35_halo_shutdown(const Cs35HaloIo *, Cs35HaloRuntime *);
#ifdef __cplusplus
}
#endif
#endif
