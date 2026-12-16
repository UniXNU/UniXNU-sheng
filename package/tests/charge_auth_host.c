/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise the GLINK byte order, HMAC-SHA256 verification, SVID/PDO2 discovery
 * backoff, Xiaomi 6A A-to-C / non-DRP direct-VDM fallback, VDM retry recovery,
 * and late PD->PD_PPS re-probing against an independent HMAC implementation. */
#include "../ShengChargeAuth.h"
#ifdef __APPLE__
#include <CommonCrypto/CommonHMAC.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
static void require(int ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
    ++g_checks;
}
static uint32_t word(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;}
static void store(uint8_t *p, uint32_t value) {for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(value>>(8*i));}

#ifdef __APPLE__
static void hmac(const uint8_t *key, uint32_t n, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    CCHmac(kCCHmacAlgSHA256, key, n, message, bytes, digest);
}
#else
/* Independent clean-room FIPS-180-4 SHA-256 + RFC 2104 HMAC-SHA256 peer for Linux host testing. */
typedef struct {
    uint32_t h[8];
    uint64_t bits;
    uint8_t buf[64];
    uint32_t len;
} PeerSha256;

static uint32_t ror32(uint32_t x, unsigned n) {return (x >> n) | (x << (32u - n));}

static void peer_sha256_block(PeerSha256 *s, const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[4*i] << 24) | ((uint32_t)block[4*i+1] << 16) |
               ((uint32_t)block[4*i+2] << 8) | (uint32_t)block[4*i+3];
    }
    for (unsigned i = 16; i < 64; ++i) {
        const uint32_t s0 = ror32(w[i-15], 7) ^ ror32(w[i-15], 18) ^ (w[i-15] >> 3);
        const uint32_t s1 = ror32(w[i-2], 17) ^ ror32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3],
             e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + S1 + ch + k[i] + w[i];
        const uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void peer_sha256_init(PeerSha256 *s) {
    s->h[0] = 0x6a09e667u; s->h[1] = 0xbb67ae85u; s->h[2] = 0x3c6ef372u; s->h[3] = 0xa54ff53au;
    s->h[4] = 0x510e527fu; s->h[5] = 0x9b05688cu; s->h[6] = 0x1f83d9abu; s->h[7] = 0x5be0cd19u;
    s->bits = 0; s->len = 0;
}

static void peer_sha256_update(PeerSha256 *s, const uint8_t *data, uint32_t bytes) {
    s->bits += (uint64_t)bytes * 8u;
    for (uint32_t i = 0; i < bytes; ++i) {
        s->buf[s->len++] = data[i];
        if (s->len == 64u) {
            peer_sha256_block(s, s->buf);
            s->len = 0;
        }
    }
}

static void peer_sha256_final(PeerSha256 *s, uint8_t out[32]) {
    s->buf[s->len++] = 0x80u;
    if (s->len > 56u) {
        while (s->len < 64u) s->buf[s->len++] = 0;
        peer_sha256_block(s, s->buf);
        s->len = 0;
    }
    while (s->len < 56u) s->buf[s->len++] = 0;
    for (unsigned i = 0; i < 8u; ++i) s->buf[56u + i] = (uint8_t)(s->bits >> (56u - 8u * i));
    peer_sha256_block(s, s->buf);
    for (unsigned i = 0; i < 8u; ++i) {
        out[4*i] = (uint8_t)(s->h[i] >> 24);
        out[4*i+1] = (uint8_t)(s->h[i] >> 16);
        out[4*i+2] = (uint8_t)(s->h[i] >> 8);
        out[4*i+3] = (uint8_t)s->h[i];
    }
}

static void hmac(const uint8_t *key, uint32_t n, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    uint8_t kblock[64], ipad[64], opad[64], inner[32];
    memset(kblock, 0, sizeof kblock);
    if (n > 64u) {
        PeerSha256 ks;
        peer_sha256_init(&ks);
        peer_sha256_update(&ks, key, n);
        peer_sha256_final(&ks, kblock);
    } else {
        memcpy(kblock, key, n);
    }
    for (unsigned i = 0; i < 64u; ++i) {
        ipad[i] = kblock[i] ^ 0x36u;
        opad[i] = kblock[i] ^ 0x5cu;
    }
    PeerSha256 s;
    peer_sha256_init(&s);
    peer_sha256_update(&s, ipad, 64u);
    peer_sha256_update(&s, message, bytes);
    peer_sha256_final(&s, inner);

    peer_sha256_init(&s);
    peer_sha256_update(&s, opad, 64u);
    peer_sha256_update(&s, inner, 32u);
    peer_sha256_final(&s, digest);
}
#endif

static void verify_rfc4231_vectors(void) {
    /* RFC 4231 Test Case 1 & Test Case 2 official HMAC-SHA256 vectors. */
    uint8_t key1[20], out[32];
    memset(key1, 0x0b, sizeof key1);
    const uint8_t msg1[8] = {'H','i',' ','T','h','e','r','e'};
    static const uint8_t exp1[32] = {
        0xb0,0x34,0x4c,0x61,0xd8,0xdb,0x38,0x53,0x5c,0xa8,0xaf,0xce,0xaf,0x0b,0xf1,0x2b,
        0x88,0x1d,0xc2,0x00,0xc9,0x83,0x3d,0xa7,0x26,0xe9,0x37,0x6c,0x2e,0x32,0xcf,0xf7
    };
    hmac(key1, sizeof key1, msg1, sizeof msg1, out);
    require(!memcmp(out, exp1, 32), "RFC 4231 Test Case 1 HMAC-SHA256 mismatch");

    const uint8_t key2[4] = {'J','e','f','e'};
    const uint8_t msg2[28] = "what do ya want for nothing?";
    static const uint8_t exp2[32] = {
        0x5b,0xdc,0xc1,0x46,0xbf,0x60,0x75,0x4e,0x6a,0x04,0x24,0x26,0x08,0x95,0x75,0xc7,
        0x5a,0x00,0x3f,0x08,0x9d,0x27,0x39,0x83,0x9d,0xec,0x58,0xb9,0x64,0xec,0x38,0x43
    };
    hmac(key2, sizeof key2, msg2, 28, out);
    require(!memcmp(out, exp2, 32), "RFC 4231 Test Case 2 HMAC-SHA256 mismatch");
}

static void random_bytes(void *out, uint32_t bytes) {
    static uint8_t nonce;
    const uint8_t offset=bytes>1?++nonce:0;
    for (uint32_t i=0;i<bytes;i++) ((uint8_t *)out)[i]=(uint8_t)(17*i+offset);
}
static const uint8_t gauge_key[32] = {
    0x45,0xf0,0xf5,0xa0,0x23,0xb0,0x9a,0x74,0x37,0xd9,0xb8,0x5a,0x6e,0xa2,0x03,0x35,
    0x39,0x32,0x1d,0x54,0x37,0xb9,0x54,0x3f,0x3f,0x22,0x92,0xe0,0xc9,0x66,0xd6,0x75
};
static const uint8_t adapter_keys_raw[2][32] = {
    {0x5c,0x4d,0x41,0x79,0xda,0x15,0x01,0xed,0x11,0x74,0x74,0x92,0xe2,0x60,0x83,0xd9,
     0x6b,0x8f,0xbc,0x73,0xc8,0x2e,0x7b,0xdf,0x5d,0x32,0x55,0xc2,0xa0,0x36,0xa1,0xdc},
    {0x45,0x54,0xea,0x90,0x7f,0xc3,0x25,0x0d,0x20,0x78,0xbd,0x62,0x77,0xd6,0xcf,0x0c,
     0xb8,0x23,0xe6,0x22,0x58,0xd0,0x87,0x37,0x8a,0xf2,0x9c,0x46,0x6b,0x10,0x10,0x26}
};
struct firmware {
    uint8_t gauge_challenge[2][32], adapter_challenge[16];
    uint32_t gauges, verified, pd_verified, vdm, active_seed;
    int corrupt, non_xiaomi, host_role_mode, zero_pdo2_always;
    unsigned svid_zero_polls, pdo2_zero_polls, vdm_stall_passes;
};
static unsigned answer(struct firmware *f, const uint8_t *request, unsigned bytes, uint8_t *reply) {
    const uint32_t opcode=word(request+8), property=word(request+(bytes==24?16:12));
    memset(reply,0,52); store(reply,32778); store(reply+4,1); store(reply+8,opcode); store(reply+12,property);
    if (opcode==0x51) {
        if (property==1) memcpy(f->gauge_challenge[request[48]],request+16,32);
        else if (property==3 || property==0xa5) f->gauges|=property==3?1:2;
        else if (property>=0x0d && property<=0x11) {
            f->vdm=property-0x0c;
            if (property==0x10) {
                const uint8_t seed0[16]={0x05,0x77,0xe9,0xd6,0xf4,0xf5,0xc7,0x06,0x00,0x40,0x7a,0xdf,0xb8,0x67,0x74,0x8c};
                const uint8_t seed1[16]={0xb9,0x4e,0x60,0x09,0x7b,0xe1,0x37,0xad,0xf2,0xa4,0xb2,0xd6,0x84,0x59,0x51,0xa3};
                if (!memcmp(request+16,seed0,16)) f->active_seed=0;
                else if (!memcmp(request+16,seed1,16)) f->active_seed=1;
                else require(0,"MiPPS session seed word order differs from Linux");
            }
            if (property==0x11)
                for (unsigned i=0;i<16;i++) f->adapter_challenge[i]=request[16+(i&~3u)+3-(i&3u)];
        } else if (property==0x12) f->verified=word(request+20);
        else if (property==0x14) f->vdm=8;
        else if (property==0x18) f->pd_verified=word(request+20);
        return 24;
    }
    if (property==1) {
        hmac(gauge_key,32,f->gauge_challenge[request[48]],32,reply+16); return 48;
    }
    if (property==0x11) {
        uint8_t message[20], digest[32];
        memcpy(message,f->adapter_challenge,16);
        memcpy(message+16,"\x12\x34\x56\x78",4);
        hmac(adapter_keys_raw[f->active_seed % 2u],32,message,20,digest);
        if (f->corrupt) digest[0]^=1;
        for (unsigned i=0;i<16;i++) reply[16+i]=digest[(i&~3u)+3-(i&3u)];
        return 32;
    }
    uint32_t value=0;
    if (property==3) value=f->gauges&1;
    else if (property==0xa5) value=(f->gauges>>1)&1;
    else if (property==0x17) {
        if (f->svid_zero_polls) {f->svid_zero_polls--; value=0;}
        else value=f->non_xiaomi?(f->non_xiaomi==2?0:0x8086):0x2717;
    }
    else if (property==0x19) {
        if (f->zero_pdo2_always) value=0;
        else if (f->pdo2_zero_polls) {f->pdo2_zero_polls--; value=0;}
        else value=0xc0dc213c;
    }
    else if (property==0x1a) {
        if (f->vdm_stall_passes && f->vdm == 4) value = 0;
        else value = f->vdm;
    }
    else if (property==0x16) value=0x12345678;
    else if (property==0x32) value=120;
    else if (property==0x33) value=120;
    else if (property==0x1b || property==0x1c) value=1;
    store(reply+16,value); return 24;
}
static void complete(ShengChargeAuth *a, struct firmware *f, uint64_t *time) {
    unsigned guard=0; uint64_t now=*time;
    while (a->state!=ChargeDone && a->state!=ChargeFailed && guard++<800) {
        uint8_t request[52], reply[52];
        if (a->state==ChargeHostRole) {
            if (f->host_role_mode == 0) a->host_ready = 1;
            else if (f->host_role_mode == -95) a->host_ready = -95;
            else if (f->host_role_mode == -107) a->host_ready = -107;
            else if (f->host_role_mode == 2) a->host_ready = 0; /* time out deadline_ms */
        }
        if (now<a->due_ms) now=a->due_ms;
        unsigned bytes=sheng_charge_auth_next(a,now,request);
        if (!bytes) {now+=100; continue;}
        unsigned n=answer(f,request,bytes,reply);
        if (f->vdm_stall_passes && a->state==ChargeVdmState && f->vdm==4 && now >= a->deadline_ms) {
            f->vdm_stall_passes--;
        }
        if (guard==1 && f->gauges==0) {
            store(reply+12,0xa5);
            require(!sheng_charge_auth_receive(a,reply,n,now) && a->pending,"Unrelated GLINK answer consumed the authentication request");
            store(reply+12,3);
        }
        require(sheng_charge_auth_receive(a,reply,n,now),"Authentication reply was not accepted");
    }
    require(guard<800 && f->gauges==3,"Fuel-gauge authentication did not complete");
    const int expect_verified = !f->corrupt && !f->non_xiaomi && !f->zero_pdo2_always && f->host_role_mode != -107 &&
                                !(a->strict_host_role && f->host_role_mode != 0);
    if (f->host_role_mode != -107 && !(a->strict_host_role && f->host_role_mode != 0)) {
        require(f->pd_verified==(uint32_t)expect_verified && f->verified==f->pd_verified,
                "Adapter authentication published an incorrect verification result");
    }
    const uint32_t expect_state = (f->corrupt || f->host_role_mode == -107 || (a->strict_host_role && f->host_role_mode != 0))
                                      ? ChargeFailed : ChargeDone;
    require(a->state==expect_state,"Authentication did not reach its expected final state");
    *time=now;
}
static void run(struct firmware *f) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto={random_bytes,hmac};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,8,0);
    uint64_t now=0;
    complete(&a,f,&now);
    sheng_charge_auth_observe(&a,0,0,now);
    sheng_charge_auth_observe(&a,1,1,now);
    require(!a.online && !a.pending,"Reconnecting to a computer retained the prior PD authentication");
}
static void reconnect(void) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto={random_bytes,hmac};
    struct firmware old={0}, replacement={.non_xiaomi=1};
    uint8_t request[52], reply[52], ordinary[24]={0}; uint64_t now=0;
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,8,now);
    while (a.state!=ChargeGaugeDigest || !a.pending) {
        if (now<a.due_ms) now=a.due_ms;
        unsigned n=sheng_charge_auth_next(&a,now,request);
        if (!n) continue;
        if (a.state==ChargeGaugeDigest) break;
        unsigned bytes=answer(&old,request,n,reply);
        sheng_charge_auth_receive(&a,reply,bytes,now);
    }
    store(ordinary,32778); store(ordinary+4,1); store(ordinary+8,0x50); store(ordinary+12,3); store(ordinary+16,1);
    require(!sheng_charge_auth_receive(&a,ordinary,sizeof ordinary,now) && a.pending,
            "A normal battery property response consumed a pending gauge digest");
    ShengChargeAuth short_reply=a;
    store(ordinary+12,1);
    sheng_charge_auth_receive(&short_reply,ordinary,sizeof ordinary,now);
    require(!short_reply.gauge_verified && short_reply.state!=ChargeGaugeMark,
            "A scalar acknowledgement was accepted as a fuel-gauge digest");
    unsigned bytes=answer(&old,request,52,reply);
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    require(!sheng_charge_auth_next(&a,now,request),"Replacement attachment bypassed an outstanding GLINK exchange");
    sheng_charge_auth_receive(&a,reply,bytes,now);
    require(!a.pending && !a.gauge_verified && !a.adapter_verified,
            "Retired digest reply authenticated the replacement attachment");
    complete(&a,&replacement,&now);
    struct firmware second={0};
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    complete(&a,&second,&now);
    require(a.generation==3 && a.adapter_verified,"PD-to-PD replacement did not authenticate the new source");
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    sheng_charge_auth_next(&a,now,request);
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    sheng_charge_auth_timeout(&a,now+2000);
    require(!a.pending && !a.gauge_verified && !a.adapter_verified,
            "Retired request timeout retained an authenticated attachment");
    unsigned requests=0;
    unsigned rounds=0;
    while (a.state!=ChargeFailed && rounds++<100) {
        if (now<a.due_ms) now=a.due_ms;
        if (sheng_charge_auth_next(&a,now,request)) {
            now+=2000; sheng_charge_auth_timeout(&a,now); requests++;
        }
    }
    require(a.state==ChargeFailed && !a.gauge_verified && !a.adapter_verified && requests<100,
            "Unresponsive GLINK did not end authentication without publishing verification");
}
static void test_hardened_mipps_cases(void) {
    const ShengChargeCrypto crypto = {random_bytes, hmac};

    /* 1. Pre-authenticated gauges (2nd+ daily plug-in) + delayed SVID (4x 0) & PDO2 (3x 0). */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .svid_zero_polls = 4, .pdo2_zero_polls = 3};
        uint64_t now = 1000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.discovery_waits == 7,
                "Delayed SVID/PDO2 discovery failed to wait and authenticate");
    }

    /* 2. Xiaomi 120W 6A USB-A-to-C / non-DRP wall brick rejecting SET_UOR (-95) -> direct VDM fallback. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -95};
        uint64_t now = 5000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.host_fallback == 1 && a.host_fallbacks == 1,
                "Non-DRP / 6A A-to-C -95 fallback did not complete direct VDM authentication");
    }

    /* 3. Host-role deadline timeout (UCSI absent/usb=0) -> direct VDM fallback succeeds. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = 2};
        uint64_t now = 10000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.host_fallback == 1,
                "UCSI host-role deadline fallback did not authenticate");
    }

    /* 4. Strict DRP mode (charge-auth=2) refuses -95 without VDM writes, and preserves strict flag across reconnect. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -95};
        uint64_t now = 20000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_set_strict_host_role(&a, 1);
        sheng_charge_auth_reconnect(&a, now);
        require(a.strict_host_role == 1, "strict_host_role lost across reconnect");
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeFailed && !a.adapter_verified && a.result == -95 && a.writes == 0,
                "Strict DRP mode did not fail cleanly on -95");
    }

    /* 5. Disconnected port (-107 ENOTCONN) during ChargeHostRole aborts immediately without VDM writes. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -107};
        uint64_t now = 30000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeFailed && !a.adapter_verified && a.result == -107 && a.writes == 0,
                "Disconnected port (-107) sent spurious VDM writes");
    }

    /* 6. Transient VDM state timeout (-60 on first attempt) rotates seed and succeeds on 1-retry recovery. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .vdm_stall_passes = 1};
        uint64_t now = 40000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && a.vdm_retry_count == 1 && f.active_seed == 1,
                "Transient VDM timeout did not rotate seed and recover");
    }

    /* 7. Late PD (6) -> PD_PPS (8) upgrade after initial SVID==0 exhaustion re-probes once and authenticates. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .non_xiaomi = 2};
        uint64_t now = 50000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && !a.adapter_verified && a.discovery_waits == SHENG_CHARGE_DISCOVERY_MAX_TRIES,
                "Initial unadvertised SVID=0 PD pass did not finish cleanly");
        f.non_xiaomi = 0;
        sheng_charge_auth_observe(&a, 1, 8, now + 500);
        require(a.state == ChargeAdapterCheck && a.pps_reprobed == 1,
                "PD -> PD_PPS upgrade did not trigger one-shot adapter re-probe");
        now += 500;
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && f.pd_verified == 1,
                "Late PD_PPS re-probe did not authenticate Xiaomi adapter");
    }

    /* 8. Physical sheng ADSP stale-SVID capture: PC USB-C PD 3.0 port (type=6, stale SVID=0x2717,
     *    pdo2=0) finishes in 2 PDO2 checks without requesting host role (preserving USB Device link),
     *    and still re-probes cleanly if the source upgrades to PD_PPS (8) with valid PDO2. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .zero_pdo2_always = 1, .host_role_mode = -95};
        uint64_t now = 60000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && !a.adapter_verified && a.result == 0 &&
                a.discovery_waits == SHENG_CHARGE_PDO2_FIXED_PD_TRIES && a.host_fallbacks == 0 && a.writes == 0,
                "PC USB-C PD port with stale SVID=0x2717 & pdo2=0 did not finish cleanly without VDM/SET_UOR");
        f.zero_pdo2_always = 0;
        f.host_role_mode = 0;
        sheng_charge_auth_observe(&a, 1, 8, now + 400);
        require(a.state == ChargeAdapterCheck && a.pps_reprobed == 1,
                "Stale-SVID=0x2717 + pdo2=0 session did not re-probe on PD -> PD_PPS upgrade");
        now += 400;
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && f.pd_verified == 1,
                "Stale-SVID PD -> PD_PPS upgrade failed to complete MiPPS authentication");
    }
}
int main(void) {
    verify_rfc4231_vectors();
    struct firmware authentic={0}, mismatch={.corrupt=1}, standard_pps={.non_xiaomi=1};
    run(&authentic); run(&mismatch); run(&standard_pps);
    reconnect();
    test_hardened_mipps_cases();
    printf("PASS charge authentication: %u checks (RFC 4231, Linux word order, HMAC, SVID/PDO2 wait, non-DRP fallback, VDM retry, PPS upgrade)\n",
           g_checks);
    return 0;
}
