/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EGpr.h — Qualcomm Audio DSP General Packet Router (GPR) 24-byte codec.
 * Adapted from UniXNU-sheng (package/ShengGpr.h, BSD-2-Clause-Patent) for
 * Lenovo Yoga Slim 7x (X1E80100) bare-metal macOS 27.
 */
#ifndef X1E_GPR_H
#define X1E_GPR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define X1E_GPR_HEADER_BYTES        24u
#define X1E_GPR_VERSION             0u
#define X1E_GPR_DOMAIN_MODEM        1u
#define X1E_GPR_DOMAIN_ADSP         2u
#define X1E_GPR_DOMAIN_APPS         3u
#define X1E_GPR_PORT_APM            1u
#define X1E_GPR_PORT_PRM            2u
#define X1E_GPR_OP_BASIC_RESULT     0x02001005u
#define X1E_GPR_OP_APM_GET_SPF      0x01001021u
#define X1E_GPR_OP_APM_SPF_STATE    0x02001007u
#define X1E_GPR_MAX_PACKET          512u

typedef struct {
    uint32_t version, header_bytes, size;
    uint32_t dst_domain, src_domain, src_port, dst_port, token, opcode;
    const uint8_t *payload;
    uint32_t payload_bytes;
} X1EGprPacket;

enum {
    X1EGprOk = 0,
    X1EGprShort = -1,
    X1EGprBadVersion = -2,
    X1EGprBadHeader = -3,
    X1EGprBadSize = -4
};

uint32_t x1e_gpr_encode(uint8_t *out, uint32_t capacity, const X1EGprPacket *p,
                        const void *payload, uint32_t payload_bytes);
int x1e_gpr_decode(const uint8_t *in, uint32_t length, X1EGprPacket *p);
int x1e_gpr_basic_result(const X1EGprPacket *p, uint32_t *opcode, uint32_t *status);

#ifdef __cplusplus
}
#endif
#endif
