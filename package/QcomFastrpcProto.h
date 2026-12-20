/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding C11 FastRPC wire protocol for SM8550 ADSP "fastrpcglink-apps-dsp"
 * channel (SENSORS_PD attach and listener invocations over compute-cb@3). */
#ifndef QCOM_FASTRPC_PROTO_H
#define QCOM_FASTRPC_PROTO_H

#include <stdint.h>
#include <stddef.h>

#define QCOM_FASTRPC_INIT_HANDLE              1u
#define QCOM_FASTRPC_RMID_INIT_ATTACH         0u
#define QCOM_FASTRPC_RMID_INIT_CREATE_STATIC  8u
#define QCOM_FASTRPC_PD_ROOT                  0u
#define QCOM_FASTRPC_PD_USER                  1u
#define QCOM_FASTRPC_PD_SENSORS               2u
#define QCOM_FASTRPC_ALIGN                    128u
#define QCOM_FASTRPC_MAX_FDLIST               16u
#define QCOM_FASTRPC_MAX_CRCLIST              64u
#define QCOM_FASTRPC_PAGE_SIZE                4096u
#define QCOM_FASTRPC_SID_INDEX                3ull /* SM8550 compute-cb@3 (SIDs 0x1003/0x1083/0x1063) */

#define QCOM_FASTRPC_SCALARS(method, inbufs, outbufs) \
    ((((uint32_t)(method) & 0x1fu) << 24) | (((uint32_t)(inbufs) & 0xffu) << 16) | (((uint32_t)(outbufs) & 0xffu) << 8))

#pragma pack(push, 1)

typedef struct {
    uint64_t pv;
    uint64_t len;
} QcomFastrpcRemoteBuf;

typedef struct {
    uint32_t num;
    uint32_t pgidx;
} QcomFastrpcInvokeBuf;

typedef struct {
    uint64_t addr;
    uint64_t size;
} QcomFastrpcPhyPage;

typedef struct {
    int32_t  client_id;
    int32_t  tid;
    uint64_t ctx;
    uint32_t handle;
    uint32_t sc;
    uint64_t addr;
    uint64_t size;
} QcomFastrpcMsg;

typedef struct {
    uint64_t ctx;
    int32_t  retval;
} QcomFastrpcInvokeRsp;

#pragma pack(pop)

static inline uint32_t qcom_fastrpc_align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static inline uint32_t qcom_fastrpc_meta_size(uint32_t nscalars)
{
    return (uint32_t)(
        (sizeof(QcomFastrpcRemoteBuf) + sizeof(QcomFastrpcInvokeBuf) + sizeof(QcomFastrpcPhyPage)) * nscalars +
        sizeof(uint64_t) * QCOM_FASTRPC_MAX_FDLIST +
        sizeof(uint32_t) * QCOM_FASTRPC_MAX_CRCLIST +
        sizeof(uint32_t));
}

static inline uint64_t qcom_fastrpc_iova(uint64_t pa)
{
    return (QCOM_FASTRPC_SID_INDEX << 32) | (pa & 0xffffffffull);
}

static inline int qcom_fastrpc_parse_rsp(const uint8_t *data, uint32_t len, uint64_t *out_ctx, int32_t *out_rv)
{
    if (!data || len < sizeof(QcomFastrpcInvokeRsp)) return -1;
    const QcomFastrpcInvokeRsp *rsp = (const QcomFastrpcInvokeRsp *)data;
    if (out_ctx) *out_ctx = rsp->ctx;
    if (out_rv) *out_rv = rsp->retval;
    return 0;
}

static inline int qcom_fastrpc_build_attach_pd(
    uint8_t *page_va, uint64_t page_pa, uint32_t seq, int32_t client_id, uint32_t pd, QcomFastrpcMsg *out_msg)
{
    if (!page_va || !page_pa || !out_msg || (page_pa & (QCOM_FASTRPC_PAGE_SIZE - 1u)) != 0u) return -1;
    for (uint32_t i = 0; i < QCOM_FASTRPC_PAGE_SIZE; ++i) page_va[i] = 0;

    const uint32_t metalen = qcom_fastrpc_meta_size(1u);
    const uint32_t arg_off = qcom_fastrpc_align_up(metalen, QCOM_FASTRPC_ALIGN);
    if (arg_off + 16u > QCOM_FASTRPC_PAGE_SIZE) return -1;

    QcomFastrpcRemoteBuf *rpra = (QcomFastrpcRemoteBuf *)page_va;
    QcomFastrpcInvokeBuf *list = (QcomFastrpcInvokeBuf *)(rpra + 1);
    QcomFastrpcPhyPage   *pgs  = (QcomFastrpcPhyPage *)(list + 1);
    const uint64_t iova = qcom_fastrpc_iova(page_pa);

    rpra[0].pv  = (uint64_t)arg_off;
    rpra[0].len = sizeof(int32_t);
    list[0].num = 1u;
    list[0].pgidx = 0u;
    pgs[0].addr = iova;
    pgs[0].size = QCOM_FASTRPC_PAGE_SIZE;

    *(int32_t *)(page_va + arg_off) = client_id;

    out_msg->client_id = 0; /* kernel invoke */
    out_msg->tid       = 1;
    out_msg->ctx       = ((uint64_t)(seq ? seq : 1u) << 16) | (uint64_t)(pd & 0x3u);
    out_msg->handle    = QCOM_FASTRPC_INIT_HANDLE;
    out_msg->sc        = QCOM_FASTRPC_SCALARS(QCOM_FASTRPC_RMID_INIT_ATTACH, 1u, 0u);
    out_msg->addr      = iova;
    out_msg->size      = QCOM_FASTRPC_PAGE_SIZE;
    return 0;
}

static inline int qcom_fastrpc_build_attach_sns(
    uint8_t *page_va, uint64_t page_pa, uint32_t seq, int32_t client_id, QcomFastrpcMsg *out_msg)
{
    return qcom_fastrpc_build_attach_pd(page_va, page_pa, seq, client_id, QCOM_FASTRPC_PD_SENSORS, out_msg);
}

static inline int qcom_fastrpc_build_remotectl_open(
    uint8_t *page_va, uint64_t page_pa, uint32_t seq, int32_t client_id, uint32_t pd,
    const char *name, uint32_t *out0_off_ret, QcomFastrpcMsg *out_msg)
{
    if (!page_va || !page_pa || !name || !out_msg || (page_pa & (QCOM_FASTRPC_PAGE_SIZE - 1u)) != 0u) return -1;
    uint32_t nlen = 0;
    while (name[nlen] && nlen < 120u) ++nlen;
    const uint32_t str_bytes = nlen + 1u;
    const uint32_t err_bytes = 64u;
    for (uint32_t i = 0; i < QCOM_FASTRPC_PAGE_SIZE; ++i) page_va[i] = 0;

    const uint32_t metalen = qcom_fastrpc_meta_size(4u);
    const uint32_t off0 = qcom_fastrpc_align_up(metalen, QCOM_FASTRPC_ALIGN);
    const uint32_t off1 = qcom_fastrpc_align_up(off0 + 8u, QCOM_FASTRPC_ALIGN);
    const uint32_t off2 = qcom_fastrpc_align_up(off1 + str_bytes, QCOM_FASTRPC_ALIGN);
    const uint32_t off3 = qcom_fastrpc_align_up(off2 + 8u, QCOM_FASTRPC_ALIGN);
    if (off3 + err_bytes > QCOM_FASTRPC_PAGE_SIZE) return -1;

    QcomFastrpcRemoteBuf *rpra = (QcomFastrpcRemoteBuf *)page_va;
    QcomFastrpcInvokeBuf *list = (QcomFastrpcInvokeBuf *)(rpra + 4);
    QcomFastrpcPhyPage   *pgs  = (QcomFastrpcPhyPage *)(list + 4);
    const uint64_t iova = qcom_fastrpc_iova(page_pa);

    rpra[0].pv = off0; rpra[0].len = 8u;
    rpra[1].pv = off1; rpra[1].len = str_bytes;
    rpra[2].pv = off2; rpra[2].len = 8u;
    rpra[3].pv = off3; rpra[3].len = err_bytes;

    for (uint32_t i = 0; i < 4u; ++i) {
        list[i].num = 1u;
        list[i].pgidx = i;
        pgs[i].addr = iova;
        pgs[i].size = QCOM_FASTRPC_PAGE_SIZE;
    }

    uint32_t *in0 = (uint32_t *)(page_va + off0);
    in0[0] = str_bytes;
    in0[1] = err_bytes;
    for (uint32_t i = 0; i < nlen; ++i) page_va[off1 + i] = (uint8_t)name[i];
    page_va[off1 + nlen] = 0;

    if (out0_off_ret) *out0_off_ret = off2;

    out_msg->client_id = client_id;
    out_msg->tid       = client_id;
    out_msg->ctx       = ((uint64_t)(seq ? seq : 1u) << 16) | (uint64_t)(pd & 0x3u);
    out_msg->handle    = 0u; /* remotectl handle */
    out_msg->sc        = QCOM_FASTRPC_SCALARS(0u, 2u, 2u);
    out_msg->addr      = iova;
    out_msg->size      = QCOM_FASTRPC_PAGE_SIZE;
    return 0;
}

static inline int qcom_fastrpc_build_invoke0(
    uint8_t *page_va, uint64_t page_pa, uint32_t seq, int32_t client_id, uint32_t pd,
    uint32_t handle, uint32_t mid, QcomFastrpcMsg *out_msg)
{
    if (!page_va || !page_pa || !out_msg || (page_pa & (QCOM_FASTRPC_PAGE_SIZE - 1u)) != 0u) return -1;
    for (uint32_t i = 0; i < QCOM_FASTRPC_PAGE_SIZE; ++i) page_va[i] = 0;
    const uint64_t iova = qcom_fastrpc_iova(page_pa);

    out_msg->client_id = client_id;
    out_msg->tid       = client_id;
    out_msg->ctx       = ((uint64_t)(seq ? seq : 1u) << 16) | (uint64_t)(pd & 0x3u);
    out_msg->handle    = handle;
    out_msg->sc        = QCOM_FASTRPC_SCALARS(mid, 0u, 0u);
    out_msg->addr      = iova;
    out_msg->size      = QCOM_FASTRPC_PAGE_SIZE;
    return 0;
}

#endif /* QCOM_FASTRPC_PROTO_H */
