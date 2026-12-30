/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Adapted from Baldur for Xiaomi Pad 6S Pro (sheng, SM8550)
 * Hexagon HTP v73 Compute DSP (CDSP / NPU) Public Kernel API.
 */
#ifndef BALDUR_CDSP_H
#define BALDUR_CDSP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "BaldurCdspAbi.h"

#ifdef __cplusplus
extern "C" {
#endif

void baldur_cdsp_start(void);
int  baldur_cdsp_ready(void);

/* Internal bridge between BaldurCdspPas.cpp and BaldurCdspService.cpp */
bool baldur_cdsp_service_publish(void);
int  baldur_cdsp_get_status(struct baldur_cdsp_status_out *out);
void *baldur_cdsp_session_open(void);
void  baldur_cdsp_session_close(void *sess);
int   baldur_cdsp_session_attach(void *sess, const struct baldur_cdsp_attach_req *req,
                                 struct baldur_cdsp_attach_out *out);
int   baldur_cdsp_session_create_pd(void *sess, const struct baldur_cdsp_attach_req *req,
                                    struct baldur_cdsp_attach_out *out);
int   baldur_cdsp_session_alloc_dma(void *sess, uint64_t size,
                                    struct baldur_cdsp_alloc_dma_out *out);
int   baldur_cdsp_session_import_input(void *sess, uint64_t address, uint64_t size,
                                       struct baldur_cdsp_alloc_dma_out *out);
int   baldur_cdsp_session_free_dma(void *sess, uint32_t handle);
void *baldur_cdsp_session_lookup_dma_desc(void *sess, uint32_t handle); /* returns retained IOBufferMemoryDescriptor* */
int   baldur_cdsp_session_direct(void *sess, const struct baldur_cdsp_invoke_req *req,
                                 struct baldur_cdsp_invoke_out *out);
int   baldur_cdsp_session_invoke(void *sess, const struct baldur_cdsp_invoke_req *req,
                                 struct baldur_cdsp_invoke_out *out);
int   baldur_cdsp_session_get_dsp_info(void *sess, struct baldur_cdsp_dsp_info_out *out);
int   baldur_cdsp_session_mem_map(void *sess, const struct baldur_cdsp_mem_map_req *req,
                                  bool is_unmap, struct baldur_cdsp_mem_map_out *out);
int   baldur_cdsp_session_listener_start(void *sess,
                                         const struct baldur_cdsp_listener_req *req,
                                         struct baldur_cdsp_listener_out *out);

#ifdef __cplusplus
}
#endif

#endif /* BALDUR_CDSP_H */
