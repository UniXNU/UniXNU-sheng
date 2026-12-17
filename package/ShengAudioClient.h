/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_AUDIO_CLIENT_H
#define SHENG_AUDIO_CLIENT_H
#include "ShengAudioAbi.h"

/* The service serializes these operations. Each connection owns at most one
 * reference per direction. Mapping diagnostics does not acquire a reference. */
typedef struct {uint32_t users[2];} ShengAudioUsers;
typedef struct {uint32_t directions, closed;} ShengAudioClient;
typedef int (*ShengAudioRequest)(uint32_t selector);

static inline int sheng_audio_client_request(ShengAudioUsers *users, ShengAudioClient *client,
                                            uint32_t selector, ShengAudioRequest request) {
    if (client->closed || selector>ShengAudioStopInput) return -1;
    const unsigned direction=selector>>1;
    const uint32_t bit=1u<<direction;
    if (!(selector&1)) {
        if (client->directions&bit) return 0;
        if (users->users[direction]==UINT32_MAX) return -1;
        if (!users->users[direction] && request(selector)) return -1;
        ++users->users[direction];
        client->directions|=bit;
    } else {
        if (!(client->directions&bit)) return 0;
        if (!users->users[direction]) return -1;
        if (users->users[direction]==1 && request(selector)) return -1;
        --users->users[direction];
        client->directions&=~bit;
    }
    return 0;
}

static inline void sheng_audio_client_close(ShengAudioUsers *users, ShengAudioClient *client,
                                           ShengAudioRequest request) {
    if (client->closed) return;
    client->closed=1;
    for (unsigned direction=0;direction<2;++direction) {
        if (!(client->directions&(1u<<direction))) continue;
        if (users->users[direction] && !--users->users[direction])
            (void)request(direction ? ShengAudioStopInput : ShengAudioStopOutput);
    }
    client->directions=0;
}
#endif
