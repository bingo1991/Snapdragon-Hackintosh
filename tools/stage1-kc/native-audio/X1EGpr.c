/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EGpr.c — Qualcomm Audio DSP GPR 24-byte packet encoder/decoder.
 * Adapted from UniXNU-sheng (package/ShengGpr.c, BSD-2-Clause-Patent).
 */
#include "X1EGpr.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t x1e_gpr_encode(uint8_t *out, uint32_t capacity, const X1EGprPacket *p,
                        const void *payload, uint32_t payload_bytes)
{
    if (!out || !p) return 0;
    if (payload_bytes > X1E_GPR_MAX_PACKET - X1E_GPR_HEADER_BYTES || (payload_bytes && !payload))
        return 0;
    const uint32_t size = X1E_GPR_HEADER_BYTES + payload_bytes;
    if (size > capacity) return 0;
    put32(out, (X1E_GPR_VERSION & 0xfu) | ((X1E_GPR_HEADER_BYTES / 4u) << 4) | (size << 8));
    put32(out + 4, (p->dst_domain & 0xffu) | ((p->src_domain & 0xffu) << 8));
    put32(out + 8, p->src_port);
    put32(out + 12, p->dst_port);
    put32(out + 16, p->token);
    put32(out + 20, p->opcode);
    for (uint32_t i = 0; i < payload_bytes; ++i)
        out[X1E_GPR_HEADER_BYTES + i] = ((const uint8_t *)payload)[i];
    return size;
}

int x1e_gpr_decode(const uint8_t *in, uint32_t length, X1EGprPacket *p)
{
    if (!in || !p || length < X1E_GPR_HEADER_BYTES) return X1EGprShort;
    const uint32_t w0 = le32(in), w1 = le32(in + 4);
    p->version = w0 & 0xfu;
    p->header_bytes = ((w0 >> 4) & 0xfu) * 4u;
    p->size = w0 >> 8;
    if (p->version != X1E_GPR_VERSION) return X1EGprBadVersion;
    if (p->header_bytes < X1E_GPR_HEADER_BYTES) return X1EGprBadHeader;
    if (p->size < p->header_bytes || p->size > length) return X1EGprBadSize;
    p->dst_domain = w1 & 0xffu;
    p->src_domain = (w1 >> 8) & 0xffu;
    p->src_port = le32(in + 8);
    p->dst_port = le32(in + 12);
    p->token = le32(in + 16);
    p->opcode = le32(in + 20);
    p->payload = in + p->header_bytes;
    p->payload_bytes = p->size - p->header_bytes;
    return X1EGprOk;
}

int x1e_gpr_basic_result(const X1EGprPacket *p, uint32_t *opcode, uint32_t *status)
{
    if (!p || !opcode || !status || p->opcode != X1E_GPR_OP_BASIC_RESULT || p->payload_bytes < 8u)
        return -1;
    *opcode = le32(p->payload);
    *status = le32(p->payload + 4);
    return 0;
}
