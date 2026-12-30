/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Clients of the audio DSP (AdspProbe.cpp): a client registers a GLINK channel by name at any time (before or after the DSP is up) and
 * gets its state and messages through callbacks that run on the DSP thread; they must not block (copy what they need and wake their own
 * thread). Sends are queued and go out from the DSP thread, so a caller never waits for the DSP. */
#ifndef SHENG_ADSP_H
#define SHENG_ADSP_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_ADSP_MAX_MESSAGE 1200u

typedef struct ShengAdspChannel ShengAdspChannel;
typedef struct {
    void (*state)(void *context, int up);
    void (*receive)(void *context, const uint8_t *data, uint32_t length);
} ShengAdspClient;

/* Registers the channel; intent_size/intent_count are the receive buffers offered to the DSP. initiator: we open it (otherwise we answer
 * the DSP's open). Returns null when out of slots or memory. Weak-imported by clients: the DSP code may be absent from a build. */
ShengAdspChannel *sheng_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                     const ShengAdspClient *client, void *context);
/* Queues one message (at most SHENG_ADSP_MAX_MESSAGE bytes): 0 queued, -1 queue full or too big, -2 bad arguments. */
int sheng_adsp_send(ShengAdspChannel *channel, const void *data, uint32_t length);

/* Shared IPCC / AOSS QMP / RPMh helpers for coexisting remoteproc drivers (e.g. CDSP). */
typedef void (*ShengIpccHandler)(void *context, uint16_t client, uint16_t signal);
int sheng_ipcc_register(uint32_t client, uint32_t signal, ShengIpccHandler handler, void *context);
int sheng_ipcc_send(uint32_t client, uint32_t signal);
void sheng_ipcc_get_stats(uint32_t *irqs, uint32_t *unhandled, uint32_t *storms);
int sheng_aoss_qmp_send(const char *msg, uint32_t timeout_ms);
int sheng_cdsp_proxy_vote(int enable);
uint32_t sheng_adsp_boot_state(void);

#ifdef __cplusplus
}
#endif
#endif
