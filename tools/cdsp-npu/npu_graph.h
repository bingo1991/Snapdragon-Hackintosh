/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * npu_graph.h: 4-thread HVX DWConv3x3, HMX W8A8 INT8, elementwise/norm/pool/resize,
 * and 8 MB VTCM EXEC_GRAPH bytecode executor for Snapdragon X Elite CDSP.
 */
#ifndef X1E_NPU_GRAPH_H
#define X1E_NPU_GRAPH_H

#include "npu_hmx_ops.h"

/* Forward declarations from npu_skel.c */
static inline void l2flush_range(void *addr, size_t size);
static inline HVX_Vector qf32_even_odd_to_f16(HVX_Vector acc_even_qf32, HVX_Vector acc_odd_qf32);

/* ==================== Fast 4-Thread HVX DWConv3x3 (NCHW + NHWC) ==================== */

typedef struct {
    uint32_t C, H, W, stride, pad, act, H_out, W_out, nhwc, N_batch;
    const __fp16 *in;
    const __fp16 *wt;
    const __fp16 *bias;
    __fp16 *out;
} dwconv3_v2_ctx_t;

static void dwconv3_v2_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const dwconv3_v2_ctx_t *p = (const dwconv3_v2_ctx_t *)vctx;
    const uint32_t HW_in = p->H * p->W;
    const uint32_t HW_out = p->H_out * p->W_out;

    if (p->nhwc) {
        /* NHWC: wt[9, C] or [3, 3, C] (or [C, 9]? Expect [KH, KW, C] if contiguous, or [C, 9]?)
         * Wait: standard CoreML/TFLite/ONNX depthwise in NHWC stores [KH, KW, C] or [C, 9];
         * in X1E_NPU_FLAG_NHWC keep wt[C, 9] consistent unless weight is packed. Let's use [C, 9]
         * or if C is multiple of 64 we can gather 64 weights or load [KH, KW, C] if flag.
         * Better: keep wt layout [C, 9] across both NCHW & NHWC OR handle [9, C] via flag.
         * Actually for NHWC, transpose wt[C, 9] -> wt_nhwc[9, C] in small scratch makes inner loop
         * pure 128B HVX FMA across C channels (64 channels/inst)! Here handle [C, 9] cleanly & vectorize C! */
        const uint32_t P = p->N_batch * HW_out;
        const uint32_t chunk = (P + nt - 1u) / nt;
        const uint32_t ps = tid * chunk;
        uint32_t pe = ps + chunk;
        if (pe > P) pe = P;
        const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);

        uint32_t c = 0u;
        for (; c + 64u <= p->C; c += 64u) {
            HVX_Vector vw[9];
            __fp16 wbuf[64] __attribute__((aligned(128)));
            for (uint32_t k = 0u; k < 9u; ++k) {
                for (uint32_t ci = 0u; ci < 64u; ++ci) wbuf[ci] = p->wt[(size_t)(c + ci) * 9u + k];
                vw[k] = *(const HVX_Vector *)wbuf;
            }
            HVX_Vector vb = p->bias ? hvx_loadu_masked_f16(p->bias + c, 64u) : Q6_V_vzero();
            HVX_VectorPair bp = Q6_Wqf32_vmpy_VhfVhf(vb, v1);
            HVX_Vector be = Q6_V_lo_W(bp), bo = Q6_V_hi_W(bp);

            for (uint32_t gp = ps; gp < pe; ++gp) {
                const uint32_t nb = gp / HW_out;
                const uint32_t rem = gp % HW_out;
                const uint32_t oh = rem / p->W_out;
                const uint32_t ow = rem % p->W_out;
                const __fp16 *in_b = p->in + (size_t)nb * HW_in * p->C;
                __fp16 *out_px = p->out + (size_t)gp * p->C + c;

                HVX_Vector ae = p->bias ? be : Q6_V_vzero();
                HVX_Vector ao = p->bias ? bo : Q6_V_vzero();
                for (uint32_t kh = 0u; kh < 3u; ++kh) {
                    const int32_t ih = (int32_t)(oh * p->stride + kh) - (int32_t)p->pad;
                    if (ih < 0 || (uint32_t)ih >= p->H) continue;
                    const __fp16 *ir = in_b + (size_t)ih * p->W * p->C + c;
                    for (uint32_t kw = 0u; kw < 3u; ++kw) {
                        const int32_t iw = (int32_t)(ow * p->stride + kw) - (int32_t)p->pad;
                        if (iw >= 0 && (uint32_t)iw < p->W) {
                            HVX_Vector vi = hvx_loadu_masked_f16(ir + (size_t)(uint32_t)iw * p->C, 64u);
                            HVX_VectorPair pr = Q6_Wqf32_vmpy_VhfVhf(vi, vw[kh * 3u + kw]);
                            ae = Q6_Vqf32_vadd_Vqf32Vqf32(ae, Q6_V_lo_W(pr));
                            ao = Q6_Vqf32_vadd_Vqf32Vqf32(ao, Q6_V_hi_W(pr));
                        }
                    }
                }
                HVX_Vector res = qf32_even_odd_to_f16(ae, ao);
                res = hmx_vec_add_bias_act_f16(res, Q6_V_vzero(), 0u, p->act);
                hvx_storeu_f16_unaligned(out_px, res);
            }
        }
        if (c < p->C) {
            for (uint32_t gp = ps; gp < pe; ++gp) {
                const uint32_t nb = gp / HW_out;
                const uint32_t rem = gp % HW_out;
                const uint32_t oh = rem / p->W_out;
                const uint32_t ow = rem % p->W_out;
                const __fp16 *in_b = p->in + (size_t)nb * HW_in * p->C;
                __fp16 *out_px = p->out + (size_t)gp * p->C;
                for (uint32_t ci = c; ci < p->C; ++ci) {
                    float acc = p->bias ? (float)p->bias[ci] : 0.0f;
                    const __fp16 *wc = p->wt + (size_t)ci * 9u;
                    for (uint32_t kh = 0u; kh < 3u; ++kh) {
                        const int32_t ih = (int32_t)(oh * p->stride + kh) - (int32_t)p->pad;
                        if (ih < 0 || (uint32_t)ih >= p->H) continue;
                        for (uint32_t kw = 0u; kw < 3u; ++kw) {
                            const int32_t iw = (int32_t)(ow * p->stride + kw) - (int32_t)p->pad;
                            if (iw >= 0 && (uint32_t)iw < p->W)
                                acc += (float)in_b[((size_t)ih * p->W + (uint32_t)iw) * p->C + ci] * (float)wc[kh * 3u + kw];
                        }
                    }
                    out_px[ci] = (__fp16)x1e_apply_act(acc, p->act);
                }
            }
        }
        return;
    }

    /* NCHW: parallelize across (N_batch * C * H_out) and vectorize ANY W_out >= 16 */
    const uint32_t total_rows = p->N_batch * p->C * p->H_out;
    const uint32_t chunk = (total_rows + nt - 1u) / nt;
    const uint32_t rs = tid * chunk;
    uint32_t re = rs + chunk;
    if (re > total_rows) re = total_rows;
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);

    for (uint32_t idx = rs; idx < re; ++idx) {
        const uint32_t nb = idx / (p->C * p->H_out);
        const uint32_t rem = idx % (p->C * p->H_out);
        const uint32_t c = rem / p->H_out;
        const uint32_t oh = rem % p->H_out;
        const __fp16 *in_c = p->in + ((size_t)nb * p->C + c) * HW_in;
        const __fp16 *w_c = p->wt + (size_t)c * 9u;
        __fp16 *out_row = p->out + (((size_t)nb * p->C + c) * p->H_out + oh) * p->W_out;
        const float bval = p->bias ? (float)p->bias[c] : 0.0f;
        const __fp16 b_h = p->bias ? p->bias[c] : (__fp16)0.0f;
        uint16_t b_u16;
        __builtin_memcpy(&b_u16, &b_h, 2u);
        const HVX_Vector vbias = p->bias ? Q6_V_vsplat_R(((uint32_t)b_u16 << 16) | b_u16) : Q6_V_vzero();

        uint32_t ow = 0u;
        if (p->stride == 1u && p->pad == 1u && p->W == p->W_out && p->W_out >= 8u && p->W_out <= 64u) {
            const uint32_t W = p->W;
            const HVX_Vector vzero = Q6_V_vzero();
            const HVX_VectorPred qw = Q6_Q_vsetq_R(2u * W);
            HVX_Vector alo = vzero, ahi = vzero;
            if (p->bias) {
                HVX_VectorPair bp = Q6_Wqf32_vmpy_VhfVhf(vbias, v1);
                alo = Q6_V_lo_W(bp); ahi = Q6_V_hi_W(bp);
            }
            const uint32_t kh_s = (oh == 0u) ? 1u : 0u;
            const uint32_t kh_e = (oh + 1u == p->H) ? 2u : 3u;
            for (uint32_t kh = kh_s; kh < kh_e; ++kh) {
                const uint32_t ih = oh + kh - 1u;
                HVX_Vector vm = x1e_ld_span_f16(in_c + (size_t)ih * W, W);
                if (W < 64u) vm = Q6_V_vmux_QVV(qw, vm, vzero);
                HVX_Vector vl = Q6_V_vlalign_VVR(vm, vzero, 2u);
                HVX_Vector vr = Q6_V_valign_VVR(vzero, vm, 2u);
                uint16_t wu0, wu1, wu2;
                __builtin_memcpy(&wu0, &w_c[kh * 3u + 0u], 2u);
                __builtin_memcpy(&wu1, &w_c[kh * 3u + 1u], 2u);
                __builtin_memcpy(&wu2, &w_c[kh * 3u + 2u], 2u);
                HVX_VectorPair p0 = Q6_Wqf32_vmpy_VhfVhf(vl, Q6_V_vsplat_R(((uint32_t)wu0 << 16) | wu0));
                HVX_VectorPair p1 = Q6_Wqf32_vmpy_VhfVhf(vm, Q6_V_vsplat_R(((uint32_t)wu1 << 16) | wu1));
                HVX_VectorPair p2 = Q6_Wqf32_vmpy_VhfVhf(vr, Q6_V_vsplat_R(((uint32_t)wu2 << 16) | wu2));
                alo = Q6_Vqf32_vadd_Vqf32Vqf32(alo, Q6_V_lo_W(p0));
                ahi = Q6_Vqf32_vadd_Vqf32Vqf32(ahi, Q6_V_hi_W(p0));
                alo = Q6_Vqf32_vadd_Vqf32Vqf32(alo, Q6_V_lo_W(p1));
                ahi = Q6_Vqf32_vadd_Vqf32Vqf32(ahi, Q6_V_hi_W(p1));
                alo = Q6_Vqf32_vadd_Vqf32Vqf32(alo, Q6_V_lo_W(p2));
                ahi = Q6_Vqf32_vadd_Vqf32Vqf32(ahi, Q6_V_hi_W(p2));
            }
            HVX_Vector res = qf32_even_odd_to_f16(alo, ahi);
            if (p->act != X1E_NPU_ACT_NONE) res = hmx_vec_add_bias_act_f16(res, vzero, 0u, p->act);
            if (W == 64u) hvx_storeu_f16_unaligned(out_row, res);
            else x1e_vstoreu_bytes(out_row, res, 2u * W);
            continue;
        }
        if (p->stride == 1u && p->W_out >= 8u) {
            const uint32_t ow_safe_s = p->pad;
            const uint32_t ow_safe_e = (p->W >= (2u - p->pad)) ? (p->W - 2u + p->pad) : 0u;
            while (ow < ow_safe_s && ow < p->W_out) {
                float acc = bval;
                for (uint32_t kh = 0u; kh < 3u; ++kh) {
                    const int32_t ih = (int32_t)(oh + kh) - (int32_t)p->pad;
                    if (ih < 0 || (uint32_t)ih >= p->H) continue;
                    const __fp16 *ir = in_c + (size_t)ih * p->W;
                    for (uint32_t kw = 0u; kw < 3u; ++kw) {
                        const int32_t iw = (int32_t)(ow + kw) - (int32_t)p->pad;
                        if (iw >= 0 && (uint32_t)iw < p->W) acc += (float)ir[iw] * (float)w_c[kh * 3u + kw];
                    }
                }
                out_row[ow++] = (__fp16)x1e_apply_act(acc, p->act);
            }
            const uint32_t lim = (ow_safe_e < p->W_out) ? ow_safe_e : p->W_out;
            /* Vectorize even when remaining interior width is 8..63 (masked/chunked 64-wide HVX!) */
            while (ow < lim) {
                const uint32_t rem_w = lim - ow;
                const uint32_t step = (rem_w >= 64u) ? 64u : rem_w;
                if (step < 8u) break;
                HVX_Vector ae = Q6_V_vzero(), ao = Q6_V_vzero();
                if (p->bias) {
                    HVX_VectorPair bp = Q6_Wqf32_vmpy_VhfVhf(vbias, v1);
                    ae = Q6_V_lo_W(bp); ao = Q6_V_hi_W(bp);
                }
                for (uint32_t kh = 0u; kh < 3u; ++kh) {
                    const int32_t ih = (int32_t)(oh + kh) - (int32_t)p->pad;
                    if (ih < 0 || (uint32_t)ih >= p->H) continue;
                    const __fp16 *ir = in_c + (size_t)ih * p->W + (ow - p->pad);
                    for (uint32_t kw = 0u; kw < 3u; ++kw) {
                        uint16_t wu;
                        __builtin_memcpy(&wu, &w_c[kh * 3u + kw], 2u);
                        HVX_Vector vw = Q6_V_vsplat_R(((uint32_t)wu << 16) | wu);
                        HVX_Vector vi = x1e_ld_span_f16(ir + kw, step);
                        HVX_VectorPair pr = Q6_Wqf32_vmpy_VhfVhf(vi, vw);
                        ae = Q6_Vqf32_vadd_Vqf32Vqf32(ae, Q6_V_lo_W(pr));
                        ao = Q6_Vqf32_vadd_Vqf32Vqf32(ao, Q6_V_hi_W(pr));
                    }
                }
                HVX_Vector res = qf32_even_odd_to_f16(ae, ao);
                res = hmx_vec_add_bias_act_f16(res, Q6_V_vzero(), 0u, p->act);
                if (step == 64u) {
                    hvx_storeu_f16_unaligned(out_row + ow, res);
                } else {
                    x1e_vstoreu_bytes(out_row + ow, res, step * 2u);
                }
                ow += step;
            }
        }
        for (; ow < p->W_out; ++ow) {
            float acc = bval;
            for (uint32_t kh = 0u; kh < 3u; ++kh) {
                const int32_t ih = (int32_t)(oh * p->stride + kh) - (int32_t)p->pad;
                if (ih < 0 || (uint32_t)ih >= p->H) continue;
                const __fp16 *ir = in_c + (size_t)ih * p->W;
                for (uint32_t kw = 0u; kw < 3u; ++kw) {
                    const int32_t iw = (int32_t)(ow * p->stride + kw) - (int32_t)p->pad;
                    if (iw >= 0 && (uint32_t)iw < p->W) acc += (float)ir[iw] * (float)w_c[kh * 3u + kw];
                }
            }
            out_row[ow] = (__fp16)x1e_apply_act(acc, p->act);
        }
    }
}

/* ==================== HMX W8A8 INT8 Driver (Method 8 & Graph Op 2) ==================== */
/* Supports A (FP16 quantized on-fly per row to U8, or direct U8), B (S8 [K,N] or [N,K]), scale + bias + act */
static __attribute__((noinline, minsize)) int x1e_hmx_gemm_w8a8(uint8_t *vtcm_base, uint32_t scratch_cap,
                                    uint32_t M, uint32_t N, uint32_t K, uint32_t flags,
                                    const void *A_ptr, const int8_t *B_s8,
                                    const float *w_scales, const __fp16 *bias, __fp16 *C_f16) {
    if (!vtcm_base || scratch_cap < 512u * 1024u) return -1;
    const uint32_t transB = (flags & X1E_NPU_GEMM_FLAG_TRANSB) ? 1u : 0u;
    const uint32_t a_is_u8 = (flags & (1u << 6)) ? 1u : 0u;
    const uint32_t act = (flags & X1E_NPU_FLAG_ACT_MASK) >> X1E_NPU_FLAG_ACT_SHIFT;

    const uint32_t n_nt  = (N + 31u) >> 5;
    const uint32_t n_kt  = (K + 31u) >> 5;
    const size_t wt_bytes  = (size_t)n_nt * n_kt * 1024u;
    const size_t col_ib_bytes = ((size_t)n_nt * 32u * 4u + 127u) & ~(size_t)127u;

    uint32_t M_blk = (M + 31u) & ~31u;
    if (M_blk > 256u) M_blk = 256u;
    while (M_blk > 32u) {
        uint32_t nr = (M_blk + 31u) >> 5;
        size_t need = (size_t)nr * n_kt * 2048u + wt_bytes + (size_t)nr * n_nt * 4096u
                    + col_ib_bytes + (size_t)M_blk * 4u + 128u + (a_is_u8 ? 0u : (size_t)M_blk * K) + 8192u;
        if (need <= scratch_cap) break;
        M_blk >>= 1;
    }
    const uint32_t n_r32_max = (M_blk + 31u) >> 5;
    const size_t act_cap = (size_t)n_r32_max * n_kt * 2048u;
    const size_t out_cap = (size_t)n_r32_max * n_nt * 4096u;
    const size_t aux_need = col_ib_bytes + (size_t)M_blk * 4u + 128u + (a_is_u8 ? 0u : (size_t)M_blk * K);
    if (act_cap + wt_bytes + out_cap + aux_need + 8192u > scratch_cap) {
        return -2;
    }

    uint8_t *vtcm_bias = vtcm_base;
    uint8_t *vtcm_wt   = vtcm_base + X1E_VTCM_SCRATCH_BASE_OFF;
    uint8_t *vtcm_act  = vtcm_wt + wt_bytes;
    uint8_t *vtcm_out  = vtcm_act + act_cap;
    int32_t *col_ib    = (int32_t *)(vtcm_out + out_cap);
    float   *a_scales  = (float *)((uint8_t *)col_ib + col_ib_bytes);
    uint8_t *a_u8_tmp  = (uint8_t *)(a_scales + M_blk);
    a_u8_tmp = (uint8_t *)(((uintptr_t)a_u8_tmp + 127u) & ~(uintptr_t)127u);

    x1e_w8a8_pack_s8_tiles((int8_t *)vtcm_wt, B_s8, N, K, transB);

    /* Choose shift_p so 255 * K * 127 <= 32768 * 2^p */
    uint32_t max_mag = 255u * K * 127u;
    uint32_t shift_p = 0u;
    while ((32768u << shift_p) < max_mag && shift_p < 14u) shift_p++;

    int32_t rnd = (shift_p > 0u) ? (1 << (shift_p - 1u)) : 0;
    int32_t base_ib = (32768 << shift_p) + rnd;
    if (!a_is_u8) {
        for (uint32_t c = 0u; c < n_nt * 32u; ++c) {
            int32_t sum_w = 0;
            if (c < N) {
                for (uint32_t k = 0u; k < K; ++k) {
                    sum_w += (int32_t)(transB ? B_s8[(size_t)c * K + k] : B_s8[(size_t)k * N + c]);
                }
            }
            col_ib[c] = base_ib - 128 * sum_w;
        }
    }

    int w8_hvx_lrc = x1e_hvx_lock_scoped();
    int w8_hmx_lrc = x1e_hmx_hw_lock_scoped();
    x1e_w8a8_emit_bias_zp0(vtcm_bias, shift_p, 0);

    const uint32_t cvt_hi = hmx_cvt_ctrl(0, 0, 0, 1);
    const uint32_t cvt_lo = hmx_cvt_ctrl(0, 0, 1, 0);

    for (uint32_t m0 = 0u; m0 < M; m0 += M_blk) {
        const uint32_t m_cur = (M - m0 < M_blk) ? (M - m0) : M_blk;
        const uint32_t n_r32 = (m_cur + 31u) >> 5;

        if (a_is_u8) {
            for (uint32_t r = 0u; r < m_cur; ++r) a_scales[r] = 1.0f;
            x1e_w8a8_pack_u8_tiles(vtcm_act, (const uint8_t *)A_ptr, m0, m_cur, K, K);
        } else {
            const __fp16 *A_f16 = (const __fp16 *)A_ptr;
            for (uint32_t r = 0u; r < m_cur; ++r) {
                const __fp16 *row = A_f16 + (size_t)(m0 + r) * K;
                float amax = 0.0f;
                for (uint32_t k = 0u; k < K; ++k) {
                    float v = (float)row[k];
                    float av = v < 0.0f ? -v : v;
                    if (av > amax) amax = av;
                }
                float inv = (amax > 1e-12f) ? (127.0f / amax) : 0.0f;
                a_scales[r] = (amax > 1e-12f) ? (amax / 127.0f) : 0.0f;
                uint8_t *dst_u8 = a_u8_tmp + (size_t)r * K;
                for (uint32_t k = 0u; k < K; ++k) {
                    float qf = (float)row[k] * inv + 128.5f;
                    int32_t q = (int32_t)qf;
                    if (q < 1) q = 1;
                    if (q > 255) q = 255;
                    dst_u8[k] = (uint8_t)q;
                }
            }
            x1e_w8a8_pack_u8_tiles(vtcm_act, a_u8_tmp, 0u, m_cur, K, K);
        }

        for (uint32_t j = 0u; j < n_nt; ++j) {
            const uint8_t *wt_col = vtcm_wt + (size_t)j * n_kt * 1024u;
            if (!a_is_u8) {
                HVX_Vector v_ib = *(const HVX_Vector *)(col_ib + j * 32u);
                ((HVX_Vector *)vtcm_bias)[1] = v_ib;
                ((HVX_Vector *)vtcm_bias)[3] = v_ib;
                ((HVX_Vector *)vtcm_bias)[5] = v_ib;
                ((HVX_Vector *)vtcm_bias)[7] = v_ib;
            }
            for (uint32_t i = 0u; i < n_r32; ++i) {
                const uint8_t *act_row = vtcm_act + (size_t)i * n_kt * 2048u;
                uint8_t *out_tile = vtcm_out + ((size_t)i * n_nt + j) * 4096u;
                hmx_clracc_int();
                for (uint32_t kt = 0u; kt < n_kt; kt += 32u) {
                    uint32_t nk = (n_kt - kt > 32u) ? 32u : (n_kt - kt);
                    hmx_load_mpy_deep_u8_s8_sm(act_row + (size_t)kt * 2048u, nk * 2048u - 1u,
                                               wt_col + (size_t)kt * 1024u, ((nk * 1024u - 128u) & ~127u) | 0x7Fu);
                }
                hmx_set_bias_vtcm(vtcm_bias);
                hmx_cvt_ub(cvt_hi);
                hmx_store_cvt_sm(out_tile, 2047u);
                hmx_set_bias_vtcm(vtcm_bias + 512u);
                hmx_cvt_ub(cvt_lo);
                hmx_store_cvt_sm(out_tile + 2048u, 2047u);
            }
        }
        x1e_w8a8_unpack_hilo_to_f16(vtcm_out, C_f16, m0, m_cur, a_scales, w_scales, bias, shift_p, N, act);
    }

    x1e_hmx_hw_unlock_scoped(w8_hmx_lrc);
    x1e_hvx_unlock_scoped(w8_hvx_lrc);
    return 0;
}

/* ==================== EXEC_GRAPH Bytecode Engine (Method 10) ==================== */

typedef struct {
    void     *ptr;
    uint32_t  loc;
    uint32_t  dtype;
    uint32_t  byte_size;
    uint32_t  dims[4];
} x1e_gtensor_resolved_t;

static inline uint32_t x1e_gtensor_elms(const x1e_gtensor_resolved_t *t) {
    uint32_t e = 1u;
    for (int i = 0; i < 4; ++i) e *= (t->dims[i] ? t->dims[i] : 1u);
    return e;
}

/* Inline IEEE fp16 <-> fp32 bit conversions (round-to-nearest-even). Hexagon v73 has no scalar fp16
 * ALU, so a plain (float)h / (__fp16)f is a libcall (__extendhfsf2/__truncsfhf2) costing ~50 cycles. */
static inline float x1e_h2f(uint16_t h) {
    const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    const uint32_t em = h & 0x7FFFu;
    uint32_t u;
    if (em >= 0x7C00u) u = 0x7F800000u | ((em & 0x3FFu) << 13);
    else if (em >= 0x0400u) u = (em << 13) + 0x38000000u;
    else { float f = (float)em * 5.9604644775390625e-8f; __builtin_memcpy(&u, &f, 4u); }
    u |= sign;
    float r;
    __builtin_memcpy(&r, &u, 4u);
    return r;
}

static inline uint16_t x1e_f2h(float x) {
    uint32_t u;
    __builtin_memcpy(&u, &x, 4u);
    const uint32_t sign = (u >> 16) & 0x8000u;
    u &= 0x7FFFFFFFu;
    uint32_t o;
    if (u >= 0x47800000u) {
        o = (u > 0x7F800000u) ? 0x7E00u : 0x7C00u;
    } else if (u < 0x38800000u) {
        float f;
        __builtin_memcpy(&f, &u, 4u);
        f += 0.5f;
        __builtin_memcpy(&o, &f, 4u);
        o -= 0x3F000000u;
    } else {
        const uint32_t mo = (u >> 13) & 1u;
        u += 0xC8000FFFu;
        u += mo;
        o = u >> 13;
    }
    return (uint16_t)(o | sign);
}

static inline float x1e_read_val(const x1e_gtensor_resolved_t *t, uint32_t idx) {
    if (t->dtype == X1E_NPU_DTYPE_FP32) return ((const float *)t->ptr)[idx];
    if (t->dtype == X1E_NPU_DTYPE_INT32) return (float)((const int32_t *)t->ptr)[idx];
    return x1e_h2f(((const uint16_t *)t->ptr)[idx]);
}

static inline int32_t x1e_read_i32(const x1e_gtensor_resolved_t *t, uint32_t idx) {
    if (t->dtype == X1E_NPU_DTYPE_INT32) return ((const int32_t *)t->ptr)[idx];
    if (t->dtype == X1E_NPU_DTYPE_FP32) return (int32_t)((const float *)t->ptr)[idx];
    return (int32_t)((const __fp16 *)t->ptr)[idx];
}

static inline void x1e_write_val(const x1e_gtensor_resolved_t *t, uint32_t idx, float v) {
    if (t->dtype == X1E_NPU_DTYPE_FP32) ((float *)t->ptr)[idx] = v;
    else if (t->dtype == X1E_NPU_DTYPE_INT32) ((int32_t *)t->ptr)[idx] = (int32_t)v;
    else ((uint16_t *)t->ptr)[idx] = x1e_f2h(v);
}

/* Same-dtype element copy without numeric conversion (data-movement ops) */
static inline void x1e_copy_elem(const x1e_gtensor_resolved_t *to, uint32_t di,
                                 const x1e_gtensor_resolved_t *ti, uint32_t si) {
    if (to->dtype == ti->dtype) {
        if (to->dtype == X1E_NPU_DTYPE_FP32 || to->dtype == X1E_NPU_DTYPE_INT32)
            ((uint32_t *)to->ptr)[di] = ((const uint32_t *)ti->ptr)[si];
        else if (to->dtype == X1E_NPU_DTYPE_INT8 || to->dtype == X1E_NPU_DTYPE_UINT8)
            ((uint8_t *)to->ptr)[di] = ((const uint8_t *)ti->ptr)[si];
        else
            ((uint16_t *)to->ptr)[di] = ((const uint16_t *)ti->ptr)[si];
        return;
    }
    x1e_write_val(to, di, x1e_read_val(ti, si));
}

static __attribute__((noinline)) float x1e_fast_logf(float x) {
    if (!(x > 0.0f)) return -30.0f;
    uint32_t u = 0u;
    __builtin_memcpy(&u, &x, 4u);
    int32_t exp2 = (int32_t)((u >> 23) & 0xFFu) - 127;
    uint32_t mu = (u & 0x007FFFFFu) | 0x3F800000u;
    float m = 1.0f;
    __builtin_memcpy(&m, &mu, 4u);
    if (m > 1.41421356f) { m *= 0.5f; exp2++; }
    float y = (m - 1.0f) / (m + 1.0f);
    float y2 = y * y;
    float lm = 2.0f * y * (1.0f + y2 * (0.33333333f + y2 * (0.20000000f + y2 * 0.14285714f)));
    return (float)exp2 * 0.69314718f + lm;
}

typedef struct {
    const x1e_npu_graph_op_t *op;
    const x1e_gtensor_resolved_t *ti;
    const x1e_gtensor_resolved_t *to;
} x1e_slice_pad_ctx_t;

static void x1e_slice_fast_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_slice_pad_ctx_t *c = (const x1e_slice_pad_ctx_t *)vctx;
    const x1e_npu_graph_op_t *op = c->op;
    const x1e_gtensor_resolved_t *ti = c->ti;
    const x1e_gtensor_resolved_t *to = c->to;
    uint32_t id[4], od[4], b[4], s[4], is[4];
    for (int k = 0; k < 4; ++k) {
        id[k] = op->p[k] ? op->p[k] : 1u;
        b[k]  = op->p[4 + k];
        s[k]  = op->p[8 + k] ? op->p[8 + k] : 1u;
        od[k] = to->dims[k] ? to->dims[k] : 1u;
    }
    is[0] = id[1] * id[2] * id[3]; is[1] = id[2] * id[3]; is[2] = id[3]; is[3] = 1u;
    const uint32_t esz = (ti->dtype == X1E_NPU_DTYPE_FP16) ? 2u : 4u;
    const uint32_t rows = od[0] * od[1] * od[2];
    const uint32_t chunk = (rows + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < rows) ? (r0 + chunk) : rows;
    for (uint32_t r = r0; r < r1; ++r) {
        const uint32_t o2 = r % od[2];
        const uint32_t t01 = r / od[2];
        const uint32_t o1 = t01 % od[1];
        const uint32_t o0 = t01 / od[1];
        const uint32_t si = (b[0] + o0 * s[0]) * is[0] + (b[1] + o1 * s[1]) * is[1] + (b[2] + o2 * s[2]) * is[2] + b[3];
        const uint32_t oi = r * od[3];
        __builtin_memcpy((uint8_t *)to->ptr + (size_t)oi * esz,
                         (const uint8_t *)ti->ptr + (size_t)si * esz,
                         (size_t)od[3] * esz);
    }
}

static __attribute__((noinline)) void x1e_op_slice(const x1e_npu_graph_op_t *op,
                                                    const x1e_gtensor_resolved_t *ti,
                                                    const x1e_gtensor_resolved_t *to,
                                                    x1e_pool_run_fn_t pool_run_fn) {
    uint32_t id[4], od[4], b[4], s[4], is[4];
    for (int k = 0; k < 4; ++k) {
        id[k] = op->p[k] ? op->p[k] : 1u;
        b[k]  = op->p[4 + k];
        s[k]  = op->p[8 + k] ? op->p[8 + k] : 1u;
        od[k] = to->dims[k] ? to->dims[k] : 1u;
    }
    is[0] = id[1] * id[2] * id[3]; is[1] = id[2] * id[3]; is[2] = id[3]; is[3] = 1u;
    if (s[3] == 1u && ti->dtype == to->dtype &&
        (ti->dtype == X1E_NPU_DTYPE_FP16 || ti->dtype == X1E_NPU_DTYPE_FP32 || ti->dtype == X1E_NPU_DTYPE_INT32)) {
        const uint32_t rows = od[0] * od[1] * od[2];
        x1e_slice_pad_ctx_t ctx = { op, ti, to };
        pool_run_fn((rows * od[3] >= 4096u && rows >= 4u) ? 4u : 1u, x1e_slice_fast_worker, &ctx);
        return;
    }
    uint32_t oi = 0u;
    for (uint32_t o0 = 0u; o0 < od[0]; ++o0) {
        uint32_t b0 = (b[0] + o0 * s[0]) * is[0];
        for (uint32_t o1 = 0u; o1 < od[1]; ++o1) {
            uint32_t b1 = b0 + (b[1] + o1 * s[1]) * is[1];
            for (uint32_t o2 = 0u; o2 < od[2]; ++o2) {
                uint32_t b2 = b1 + (b[2] + o2 * s[2]) * is[2];
                for (uint32_t o3 = 0u; o3 < od[3]; ++o3)
                    x1e_copy_elem(to, oi++, ti, b2 + (b[3] + o3 * s[3]) * is[3]);
            }
        }
    }
}

static __attribute__((noinline, minsize)) void x1e_op_tile(const x1e_npu_graph_op_t *op,
                                                   const x1e_gtensor_resolved_t *ti,
                                                   const x1e_gtensor_resolved_t *to) {
    uint32_t id[4], od[4], is[4];
    for (int k = 0; k < 4; ++k) {
        id[k] = op->p[k] ? op->p[k] : 1u;
        od[k] = to->dims[k] ? to->dims[k] : 1u;
    }
    is[0] = id[1] * id[2] * id[3]; is[1] = id[2] * id[3]; is[2] = id[3]; is[3] = 1u;
    uint32_t oi = 0u;
    for (uint32_t o0 = 0u; o0 < od[0]; ++o0) {
        uint32_t b0 = (o0 % id[0]) * is[0];
        for (uint32_t o1 = 0u; o1 < od[1]; ++o1) {
            uint32_t b1 = b0 + (o1 % id[1]) * is[1];
            for (uint32_t o2 = 0u; o2 < od[2]; ++o2) {
                uint32_t b2 = b1 + (o2 % id[2]) * is[2];
                for (uint32_t o3 = 0u; o3 < od[3]; ++o3)
                    x1e_copy_elem(to, oi++, ti, b2 + (o3 % id[3]));
            }
        }
    }
}

static __attribute__((noinline, minsize)) void x1e_op_reduce(const x1e_npu_graph_op_t *op,
                                                     const x1e_gtensor_resolved_t *ti,
                                                     const x1e_gtensor_resolved_t *to) {
    const uint32_t kind = op->p[0];
    const uint32_t outer = op->p[1] ? op->p[1] : 1u;
    const uint32_t red   = op->p[2] ? op->p[2] : 1u;
    const uint32_t inner = op->p[3] ? op->p[3] : 1u;
    for (uint32_t o = 0u; o < outer; ++o) {
        for (uint32_t i = 0u; i < inner; ++i) {
            uint32_t dst = o * inner + i;
            if (kind == X1E_NPU_RED_MAX || kind == X1E_NPU_RED_ARGMAX) {
                float best = x1e_read_val(ti, (o * red) * inner + i);
                uint32_t best_r = 0u;
                for (uint32_t r = 1u; r < red; ++r) {
                    float v = x1e_read_val(ti, (o * red + r) * inner + i);
                    if (v > best) { best = v; best_r = r; }
                }
                x1e_write_val(to, dst, (kind == X1E_NPU_RED_ARGMAX) ? (float)best_r : best);
            } else if (kind == X1E_NPU_RED_SUM || kind == X1E_NPU_RED_MEAN) {
                float sum = 0.0f;
                for (uint32_t r = 0u; r < red; ++r) sum += x1e_read_val(ti, (o * red + r) * inner + i);
                if (kind == X1E_NPU_RED_MEAN) sum /= (float)red;
                x1e_write_val(to, dst, sum);
            } else { /* X1E_NPU_RED_LOGSUMEXP */
                float mx = x1e_read_val(ti, (o * red) * inner + i);
                for (uint32_t r = 1u; r < red; ++r) {
                    float v = x1e_read_val(ti, (o * red + r) * inner + i);
                    if (v > mx) mx = v;
                }
                float sum = 0.0f;
                for (uint32_t r = 0u; r < red; ++r) sum += x1e_fast_expf(x1e_read_val(ti, (o * red + r) * inner + i) - mx);
                x1e_write_val(to, dst, mx + x1e_fast_logf(sum));
            }
        }
    }
}

static __attribute__((noinline, minsize)) void x1e_op_gather(const x1e_npu_graph_op_t *op,
                                                     const x1e_gtensor_resolved_t *ti,
                                                     const x1e_gtensor_resolved_t *tidx,
                                                     const x1e_gtensor_resolved_t *to) {
    const uint32_t outer    = op->p[0] ? op->p[0] : 1u;
    const uint32_t axis_dim = op->p[1] ? op->p[1] : 1u;
    const uint32_t inner    = op->p[2] ? op->p[2] : 1u;
    const uint32_t K        = op->p[3] ? op->p[3] : 1u;
    const uint32_t batch    = op->p[4] ? op->p[4] : 1u;
    for (uint32_t b = 0u; b < batch; ++b) {
        for (uint32_t o = 0u; o < outer; ++o) {
            for (uint32_t k = 0u; k < K; ++k) {
                int32_t idx = x1e_read_i32(tidx, b * K + k);
                if (idx < 0) idx += (int32_t)axis_dim;
                if (idx < 0) idx = 0;
                if ((uint32_t)idx >= axis_dim) idx = (int32_t)axis_dim - 1;
                size_t sb = ((size_t)(b * outer + o) * axis_dim + (uint32_t)idx) * inner;
                size_t db = ((size_t)(b * outer + o) * K + k) * inner;
                for (uint32_t i = 0u; i < inner; ++i) x1e_copy_elem(to, (uint32_t)(db + i), ti, (uint32_t)(sb + i));
            }
        }
    }
}

static inline void x1e_bcast_st4(const uint32_t d[4], const uint32_t od[4], uint32_t st[4]) {
    uint32_t s = 1u;
    for (int k = 3; k >= 0; --k) {
        uint32_t dk = d[k] ? d[k] : 1u;
        st[k] = (dk == 1u && od[k] > 1u) ? 0u : s;
        s *= dk;
    }
}

/* Forward declaration (defined after HVX load/store part helpers) */
static void x1e_op_cmp_select(const x1e_npu_graph_op_t *op,
                              const x1e_gtensor_resolved_t *ta,
                              const x1e_gtensor_resolved_t *tb,
                              const x1e_gtensor_resolved_t *tc,
                              const x1e_gtensor_resolved_t *to,
                              void (*pool_run_fn)(uint32_t, void (*)(uint32_t, uint32_t, void *), void *));

static inline void x1e_pad_fill_f16(uint16_t *p, uint32_t cnt, HVX_Vector vch) {
    uint32_t x = 0u;
    for (; x + 64u <= cnt; x += 64u) hvx_storeu_f16_unaligned((__fp16 *)(p + x), vch);
    if (x < cnt) x1e_vstoreu_bytes(p + x, vch, (cnt - x) * 2u);
}

static void x1e_pad_const_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_slice_pad_ctx_t *c = (const x1e_slice_pad_ctx_t *)vctx;
    const x1e_npu_graph_op_t *op = c->op;
    const x1e_gtensor_resolved_t *ti = c->ti;
    const x1e_gtensor_resolved_t *to = c->to;
    float cval = 0.0f;
    __builtin_memcpy(&cval, &op->p[1], 4u);
    uint32_t id[4], pb[4], od[4], is[4];
    for (int k = 0; k < 4; ++k) {
        id[k] = op->p[2 + k] ? op->p[2 + k] : 1u;
        pb[k] = op->p[6 + k];
        od[k] = to->dims[k] ? to->dims[k] : 1u;
    }
    is[0] = id[1] * id[2] * id[3]; is[1] = id[2] * id[3]; is[2] = id[3]; is[3] = 1u;
    const uint16_t ch = x1e_f2h(cval);
    const HVX_Vector vch = Q6_V_vsplat_R(((uint32_t)ch << 16) | ch);
    uint16_t *dst = (uint16_t *)to->ptr;
    const uint16_t *src = (const uint16_t *)ti->ptr;
    const uint32_t rows = od[0] * od[1] * od[2];
    const uint32_t chunk = (rows + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < rows) ? (r0 + chunk) : rows;

    for (uint32_t r = r0; r < r1; ++r) {
        const uint32_t o2 = r % od[2];
        const uint32_t t01 = r / od[2];
        const uint32_t o1 = t01 % od[1];
        const uint32_t o0 = t01 / od[1];
        const int32_t i0 = (int32_t)o0 - (int32_t)pb[0];
        const int32_t i1 = (int32_t)o1 - (int32_t)pb[1];
        const int32_t i2 = (int32_t)o2 - (int32_t)pb[2];
        uint16_t *drow = dst + (size_t)r * od[3];
        if (i0 < 0 || i0 >= (int32_t)id[0] || i1 < 0 || i1 >= (int32_t)id[1] || i2 < 0 || i2 >= (int32_t)id[2]) {
            x1e_pad_fill_f16(drow, od[3], vch);
            continue;
        }
        if (pb[3]) x1e_pad_fill_f16(drow, pb[3], vch);
        const uint16_t *srow = src + (uint32_t)i0 * is[0] + (uint32_t)i1 * is[1] + (uint32_t)i2 * is[2];
        uint16_t *dc = drow + pb[3];
        uint32_t cx = 0u;
        for (; cx + 64u <= id[3]; cx += 64u) {
            HVX_Vector v = *(const HVX_UVector *)(srow + cx);
            *(HVX_UVector *)(dc + cx) = v;
        }
        if (cx < id[3]) __builtin_memcpy(dc + cx, srow + cx, (size_t)(id[3] - cx) * 2u);
        if (pb[3] + id[3] < od[3]) x1e_pad_fill_f16(drow + pb[3] + id[3], od[3] - pb[3] - id[3], vch);
    }
}

static __attribute__((noinline)) void x1e_op_pad(const x1e_npu_graph_op_t *op,
                                                  const x1e_gtensor_resolved_t *ti,
                                                  const x1e_gtensor_resolved_t *to,
                                                  x1e_pool_run_fn_t pool_run_fn) {
    const uint32_t mode = op->p[0];
    float cval = 0.0f;
    __builtin_memcpy(&cval, &op->p[1], 4u);
    uint32_t id[4], pb[4], od[4], is[4];
    for (int k = 0; k < 4; ++k) {
        id[k] = op->p[2 + k] ? op->p[2 + k] : 1u;
        pb[k] = op->p[6 + k];
        od[k] = to->dims[k] ? to->dims[k] : 1u;
    }
    is[0] = id[1] * id[2] * id[3]; is[1] = id[2] * id[3]; is[2] = id[3]; is[3] = 1u;
    uint32_t oi = 0u;
    if (mode == X1E_NPU_PAD_CONST && ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16 &&
        pb[3] + id[3] <= od[3]) {
        const uint32_t rows = od[0] * od[1] * od[2];
        x1e_slice_pad_ctx_t ctx = { op, ti, to };
        pool_run_fn((rows * od[3] >= 4096u && rows >= 4u) ? 4u : 1u, x1e_pad_const_worker, &ctx);
        return;
    }
    for (uint32_t o0 = 0u; o0 < od[0]; ++o0)
        for (uint32_t o1 = 0u; o1 < od[1]; ++o1)
            for (uint32_t o2 = 0u; o2 < od[2]; ++o2)
                for (uint32_t o3 = 0u; o3 < od[3]; ++o3) {
                    uint32_t oo[4] = { o0, o1, o2, o3 };
                    int oob = 0;
                    uint32_t ii[4];
                    for (int k = 0; k < 4; ++k) {
                        int32_t v = (int32_t)oo[k] - (int32_t)pb[k];
                        if (v < 0 || v >= (int32_t)id[k]) {
                            if (mode == X1E_NPU_PAD_CONST) { oob = 1; break; }
                            if (mode == X1E_NPU_PAD_REFLECT && id[k] > 1u) {
                                int32_t span = (int32_t)id[k] - 1;
                                while (v < 0 || v > span) v = (v < 0) ? -v : (2 * span - v);
                            } else {
                                if (v < 0) v = 0;
                                if (v >= (int32_t)id[k]) v = (int32_t)id[k] - 1;
                            }
                        }
                        ii[k] = (uint32_t)v;
                    }
                    if (oob) x1e_write_val(to, oi++, cval);
                    else x1e_copy_elem(to, oi++, ti, ii[0] * is[0] + ii[1] * is[1] + ii[2] * is[2] + ii[3]);
                }
}

/* ==================== Fast fp16 glue kernels (HVX, 4 threads, no soft-fp16 calls) ====================
 * Hexagon has no scalar fp16 ALU: every scalar (float)h / (__fp16)f is a call into __extendhfsf2 /
 * __truncsfhf2. The generic x1e_read_val/x1e_write_val loops therefore cost ~100+ cycles/element and
 * dominated cr_td (RESIZE+BIN_EW+CONCAT ~70% of 6.5 s). These paths keep everything in HVX. */

static inline HVX_Vector x1e_hvx_ew_f16(HVX_Vector va, HVX_Vector vb, uint32_t bop) {
    if (bop == X1E_NPU_BIN_MIN) return Q6_Vhf_vmin_VhfVhf(va, vb);
    if (bop == X1E_NPU_BIN_MAX) return Q6_Vhf_vmax_VhfVhf(va, vb);
    if (bop == X1E_NPU_BIN_MUL) {
        HVX_VectorPair pr = Q6_Wqf32_vmpy_VhfVhf(va, vb);
        return qf32_even_odd_to_f16(Q6_V_lo_W(pr), Q6_V_hi_W(pr));
    }
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
    HVX_VectorPair pa = Q6_Wqf32_vmpy_VhfVhf(va, v1);
    HVX_VectorPair pb = Q6_Wqf32_vmpy_VhfVhf(vb, v1);
    if (bop == X1E_NPU_BIN_DIV) {
        HVX_Vector re = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(pa)),
                                             x1e_hvx_rcp_signed_sf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(pb))));
        HVX_Vector ro = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(pa)),
                                             x1e_hvx_rcp_signed_sf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(pb))));
        return qf32_even_odd_to_f16(re, ro);
    }
    HVX_Vector lo = (bop == X1E_NPU_BIN_ADD) ? Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(pa), Q6_V_lo_W(pb))
                                             : Q6_Vqf32_vsub_Vqf32Vqf32(Q6_V_lo_W(pa), Q6_V_lo_W(pb));
    HVX_Vector hi = (bop == X1E_NPU_BIN_ADD) ? Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(pa), Q6_V_hi_W(pb))
                                             : Q6_Vqf32_vsub_Vqf32Vqf32(Q6_V_hi_W(pa), Q6_V_hi_W(pb));
    return qf32_even_odd_to_f16(lo, hi);
}

/* Store the first n (<64) halfwords of v without touching memory past ptr+n (bit copies only). */
static inline void x1e_hvx_store_part_f16(__fp16 *ptr, HVX_Vector v, uint32_t n) {
    if (n) x1e_vstoreu_bytes(ptr, v, 2u * (n > 64u ? 64u : n));
}

/* Load n (<=64) halfwords, zero-padded; never touches a 128B block holding no requested element. */
static inline HVX_Vector x1e_hvx_load_part_f16(const __fp16 *ptr, uint32_t n) {
    if (n >= 64u) return hvx_loadu_masked_f16(ptr, 64u);
    if (n == 0u) return Q6_V_vzero();
    return Q6_V_vmux_QVV(Q6_Q_vsetq_R(2u * n), x1e_ld_span_f16(ptr, n), Q6_V_vzero());
}

typedef struct {
    const __fp16 *a, *b;
    __fp16 *o;
    uint32_t rows, run, total;  /* rows of `run` elements; last row clipped to `total` */
    uint32_t b_mode;            /* 0: b follows a; 1: b scalar b[row % bC]; 2: b row vector (lastdim) */
    uint32_t bC, bop, act;
} x1e_ew_ctx_t;

static void x1e_ew_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_ew_ctx_t *p = (const x1e_ew_ctx_t *)vctx;
    const uint32_t chunk = (p->rows + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < p->rows) ? (r0 + chunk) : p->rows;
    for (uint32_t r = r0; r < r1; ++r) {
        const uint32_t base = r * p->run;
        if (base >= p->total) break;
        const uint32_t n = (p->total - base < p->run) ? (p->total - base) : p->run;
        const __fp16 *ap = p->a + base;
        __fp16 *op = p->o + base;
        HVX_Vector vbs = Q6_V_vzero();
        const __fp16 *bp = NULL;
        if (p->b_mode == 0u) bp = p->b + base;
        else if (p->b_mode == 2u) bp = p->b;
        else {
            uint16_t bits = ((const uint16_t *)p->b)[r % p->bC];
            vbs = Q6_V_vsplat_R(((uint32_t)bits << 16) | bits);
        }
        uint32_t i = 0u;
        for (; i + 64u <= n; i += 64u) {
            HVX_Vector va = hvx_loadu_masked_f16(ap + i, 64u);
            HVX_Vector vb = bp ? hvx_loadu_masked_f16(bp + i, 64u) : vbs;
            hvx_storeu_f16_unaligned(op + i, hmx_vec_add_bias_act_f16(x1e_hvx_ew_f16(va, vb, p->bop), Q6_V_vzero(), 0u, p->act));
        }
        if (i < n) {
            HVX_Vector va = x1e_hvx_load_part_f16(ap + i, n - i);
            HVX_Vector vb = bp ? x1e_hvx_load_part_f16(bp + i, n - i) : vbs;
            x1e_hvx_store_part_f16(op + i, hmx_vec_add_bias_act_f16(x1e_hvx_ew_f16(va, vb, p->bop), Q6_V_vzero(), 0u, p->act), n - i);
        }
    }
}

/* 4-thread HVX 4D-broadcast binary elementwise (fp16) */
typedef struct {
    const __fp16 *a, *b;
    __fp16 *o;
    uint32_t od[4], sa[4], sb[4];
    uint32_t bop, act;
} x1e_ew_bcast4_ctx_t;

static void x1e_ew_bcast4_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_ew_bcast4_ctx_t *p = (const x1e_ew_bcast4_ctx_t *)vctx;
    const uint32_t od1 = p->od[1], od2 = p->od[2], W = p->od[3];
    const uint32_t rows = p->od[0] * od1 * od2;
    const uint32_t chunk = (rows + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < rows) ? (r0 + chunk) : rows;
    const uint32_t sa3 = p->sa[3], sb3 = p->sb[3];

    for (uint32_t row = r0; row < r1; ++row) {
        const uint32_t o2 = row % od2;
        const uint32_t tmp0 = row / od2;
        const uint32_t o1 = tmp0 % od1;
        const uint32_t o0 = tmp0 / od1;
        const __fp16 *ap = p->a + (size_t)o0 * p->sa[0] + (size_t)o1 * p->sa[1] + (size_t)o2 * p->sa[2];
        const __fp16 *bp = p->b + (size_t)o0 * p->sb[0] + (size_t)o1 * p->sb[1] + (size_t)o2 * p->sb[2];
        __fp16 *op = p->o + (size_t)row * W;
        const HVX_Vector vas = sa3 ? Q6_V_vzero() : Q6_V_vsplat_R(((uint32_t)*(const uint16_t *)ap << 16) | *(const uint16_t *)ap);
        const HVX_Vector vbs = sb3 ? Q6_V_vzero() : Q6_V_vsplat_R(((uint32_t)*(const uint16_t *)bp << 16) | *(const uint16_t *)bp);
        uint32_t i = 0u;
        for (; i + 64u <= W; i += 64u) {
            HVX_Vector va = sa3 ? hvx_loadu_masked_f16(ap + i, 64u) : vas;
            HVX_Vector vb = sb3 ? hvx_loadu_masked_f16(bp + i, 64u) : vbs;
            HVX_Vector r = hmx_vec_add_bias_act_f16(x1e_hvx_ew_f16(va, vb, p->bop), Q6_V_vzero(), 0u, p->act);
            hvx_storeu_f16_unaligned(op + i, r);
        }
        if (i < W) {
            const uint32_t n = W - i;
            HVX_Vector va = sa3 ? x1e_hvx_load_part_f16(ap + i, n) : vas;
            HVX_Vector vb = sb3 ? x1e_hvx_load_part_f16(bp + i, n) : vbs;
            HVX_Vector r = hmx_vec_add_bias_act_f16(x1e_hvx_ew_f16(va, vb, p->bop), Q6_V_vzero(), 0u, p->act);
            x1e_hvx_store_part_f16(op + i, r, n);
        }
    }
}

/* 4-thread HVX unary activation (fp16 -> fp16) */
typedef struct {
    const __fp16 *in;
    __fp16 *out;
    uint32_t total, act;
} x1e_unary_ctx_t;

static void x1e_unary_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_unary_ctx_t *p = (const x1e_unary_ctx_t *)vctx;
    const uint32_t chunk = (((p->total + nt - 1u) / nt) + 63u) & ~63u;
    const uint32_t i0 = tid * chunk;
    if (i0 >= p->total) return;
    const uint32_t i1 = (i0 + chunk < p->total) ? (i0 + chunk) : p->total;
    uint32_t i = i0;
    for (; i + 64u <= i1; i += 64u) {
        HVX_Vector vx = hvx_loadu_masked_f16(p->in + i, 64u);
        hvx_storeu_f16_unaligned(p->out + i, hmx_vec_add_bias_act_f16(vx, Q6_V_vzero(), 0u, p->act));
    }
    if (i < i1) {
        const uint32_t n = i1 - i;
        HVX_Vector vx = x1e_hvx_load_part_f16(p->in + i, n);
        x1e_hvx_store_part_f16(p->out + i, hmx_vec_add_bias_act_f16_n(vx, Q6_V_vzero(), 0u, p->act, n), n);
    }
}

/* 4-thread HVX 4D-broadcast compare/select (fp16, v73-compatible IEEE equality) */
typedef struct {
    const __fp16 *a, *b, *c;
    __fp16 *o;
    uint32_t od[4], sa[4], sb[4], sc[4];
    uint32_t mode;
} x1e_cmp_sel_ctx_t;

static void x1e_cmp_sel_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_cmp_sel_ctx_t *p = (const x1e_cmp_sel_ctx_t *)vctx;
    const uint32_t od1 = p->od[1], od2 = p->od[2], W = p->od[3];
    const uint32_t rows = p->od[0] * od1 * od2;
    const uint32_t chunk = (rows + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < rows) ? (r0 + chunk) : rows;
    const uint32_t sa3 = p->sa[3], sb3 = p->sb[3], sc3 = p->sc[3];
    const HVX_Vector v_zero = Q6_V_vzero();
    const HVX_Vector v_one = Q6_V_vsplat_R(0x3C003C00u);
    const HVX_Vector v_absm = Q6_V_vsplat_R(0x7FFF7FFFu);

    for (uint32_t row = r0; row < r1; ++row) {
        const uint32_t o2 = row % od2;
        const uint32_t tmp0 = row / od2;
        const uint32_t o1 = tmp0 % od1;
        const uint32_t o0 = tmp0 / od1;
        const __fp16 *ap = p->a + (size_t)o0 * p->sa[0] + (size_t)o1 * p->sa[1] + (size_t)o2 * p->sa[2];
        const __fp16 *bp = p->b + (size_t)o0 * p->sb[0] + (size_t)o1 * p->sb[1] + (size_t)o2 * p->sb[2];
        const __fp16 *cp = p->c ? (p->c + (size_t)o0 * p->sc[0] + (size_t)o1 * p->sc[1] + (size_t)o2 * p->sc[2]) : NULL;
        __fp16 *op = p->o + (size_t)row * W;
        const HVX_Vector vas = sa3 ? v_zero : Q6_V_vsplat_R(((uint32_t)*(const uint16_t *)ap << 16) | *(const uint16_t *)ap);
        const HVX_Vector vbs = sb3 ? v_zero : Q6_V_vsplat_R(((uint32_t)*(const uint16_t *)bp << 16) | *(const uint16_t *)bp);
        const HVX_Vector vcs = (cp && !sc3) ? Q6_V_vsplat_R(((uint32_t)*(const uint16_t *)cp << 16) | *(const uint16_t *)cp) : v_zero;
        for (uint32_t i = 0u; i < W; i += 64u) {
            const uint32_t n = (W - i < 64u) ? (W - i) : 64u;
            HVX_Vector va = sa3 ? x1e_hvx_load_part_f16(ap + i, n) : vas;
            HVX_Vector vb = sb3 ? x1e_hvx_load_part_f16(bp + i, n) : vbs;
            HVX_Vector r;
            if (p->mode == X1E_NPU_CMP_SELECT && cp) {
                HVX_Vector vc = sc3 ? x1e_hvx_load_part_f16(cp + i, n) : vcs;
                HVX_VectorPred qz = Q6_Q_vcmp_eq_VhVh(Q6_V_vand_VV(va, v_absm), v_zero);
                r = Q6_V_vmux_QVV(qz, vc, vb);
            } else {
                HVX_VectorPred q;
                if (p->mode == X1E_NPU_CMP_GE)      q = Q6_Q_not_Q(Q6_Q_vcmp_gt_VhfVhf(vb, va));
                else if (p->mode == X1E_NPU_CMP_GT) q = Q6_Q_vcmp_gt_VhfVhf(va, vb);
                else if (p->mode == X1E_NPU_CMP_LT) q = Q6_Q_vcmp_gt_VhfVhf(vb, va);
                else {
                    HVX_Vector ab_nz = Q6_V_vand_VV(Q6_V_vor_VV(va, vb), v_absm);
                    q = Q6_Q_or_QQ(Q6_Q_vcmp_eq_VhVh(va, vb), Q6_Q_vcmp_eq_VhVh(ab_nz, v_zero));
                }
                r = Q6_V_vmux_QVV(q, v_one, v_zero);
            }
            if (n == 64u) hvx_storeu_f16_unaligned(op + i, r);
            else x1e_hvx_store_part_f16(op + i, r, n);
        }
    }
}

static __attribute__((noinline, minsize)) void x1e_op_cmp_select(const x1e_npu_graph_op_t *op,
                                                         const x1e_gtensor_resolved_t *ta,
                                                         const x1e_gtensor_resolved_t *tb,
                                                         const x1e_gtensor_resolved_t *tc,
                                                         const x1e_gtensor_resolved_t *to,
                                                         void (*pool_run_fn)(uint32_t, void (*)(uint32_t, uint32_t, void *), void *)) {
    const uint32_t mode = op->p[0];
    uint32_t od[4], sa[4], sb[4], sc[4] = {0u, 0u, 0u, 0u};
    for (int k = 0; k < 4; ++k) od[k] = to->dims[k] ? to->dims[k] : 1u;
    x1e_bcast_st4(ta->dims, od, sa);
    x1e_bcast_st4(tb->dims, od, sb);
    if (tc) x1e_bcast_st4(tc->dims, od, sc);
    if (ta->dtype == X1E_NPU_DTYPE_FP16 && tb->dtype == X1E_NPU_DTYPE_FP16 &&
        to->dtype == X1E_NPU_DTYPE_FP16 && (!tc || tc->dtype == X1E_NPU_DTYPE_FP16) &&
        sa[3] <= 1u && sb[3] <= 1u && (!tc || sc[3] <= 1u)) {
        x1e_cmp_sel_ctx_t ctx = {
            (const __fp16 *)ta->ptr, (const __fp16 *)tb->ptr,
            tc ? (const __fp16 *)tc->ptr : NULL, (__fp16 *)to->ptr,
            {od[0], od[1], od[2], od[3]}, {sa[0], sa[1], sa[2], sa[3]},
            {sb[0], sb[1], sb[2], sb[3]}, {sc[0], sc[1], sc[2], sc[3]}, mode
        };
        const uint32_t rows = od[0] * od[1] * od[2];
        const uint32_t elms = rows * od[3];
        pool_run_fn((elms >= 4096u && rows >= 4u) ? 4u : 1u, x1e_cmp_sel_worker, &ctx);
        return;
    }
    uint32_t oi = 0u;
    for (uint32_t o0 = 0u; o0 < od[0]; ++o0)
        for (uint32_t o1 = 0u; o1 < od[1]; ++o1)
            for (uint32_t o2 = 0u; o2 < od[2]; ++o2)
                for (uint32_t o3 = 0u; o3 < od[3]; ++o3) {
                    uint32_t ia = o0 * sa[0] + o1 * sa[1] + o2 * sa[2] + o3 * sa[3];
                    uint32_t ib = o0 * sb[0] + o1 * sb[1] + o2 * sb[2] + o3 * sb[3];
                    float a = x1e_read_val(ta, ia), b = x1e_read_val(tb, ib), res = 0.0f;
                    if (mode == X1E_NPU_CMP_SELECT && tc) {
                        uint32_t ic = o0 * sc[0] + o1 * sc[1] + o2 * sc[2] + o3 * sc[3];
                        res = (a != 0.0f) ? b : x1e_read_val(tc, ic);
                    } else if (mode == X1E_NPU_CMP_GE) res = (a >= b) ? 1.0f : 0.0f;
                    else if (mode == X1E_NPU_CMP_GT) res = (a > b) ? 1.0f : 0.0f;
                    else if (mode == X1E_NPU_CMP_LT) res = (a < b) ? 1.0f : 0.0f;
                    else res = (a == b) ? 1.0f : 0.0f;
                    x1e_write_val(to, oi++, res);
                }
}

/* 4-thread HVX NCHW fp16 pool for KH=2, sh=2, ph=0, sw=1, KW in {1,2}, pw in {0,1} */
typedef struct {
    const __fp16 *in;
    __fp16       *out;
    uint32_t      planes, Hi, Wi, Ho, Wo, KW, pw, is_max, act;
} x1e_pool2_sw1_ctx_t;

static void x1e_pool2_sw1_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_pool2_sw1_ctx_t *p = (const x1e_pool2_sw1_ctx_t *)vctx;
    const uint32_t items = p->planes * p->Ho;
    const uint32_t chunk = (items + nt - 1u) / nt;
    const uint32_t it0 = tid * chunk;
    const uint32_t it1 = (it0 + chunk < items) ? (it0 + chunk) : items;
    const HVX_Vector v_half = Q6_V_vsplat_R(0x38003800u); /* 0.5 */
    const HVX_Vector v_quar = Q6_V_vsplat_R(0x34003400u); /* 0.25 */
    const HVX_Vector v_ninf = Q6_V_vsplat_R(0xFBFFFBFFu); /* -65504.0 */
    const HVX_Vector v_zero = Q6_V_vzero();
    const uint32_t Wi = p->Wi, Wo = p->Wo;

    for (uint32_t it = it0; it < it1; ++it) {
        const uint32_t pl = it / p->Ho, oh = it - pl * p->Ho;
        const __fp16 *r0 = p->in + ((size_t)pl * p->Hi + 2u * oh) * Wi;
        const __fp16 *r1 = r0 + Wi;
        __fp16 *orow = p->out + ((size_t)pl * p->Ho + oh) * Wo;
        if (p->KW == 1u && p->pw == 0u) {
            for (uint32_t ow = 0u; ow < Wo; ow += 64u) {
                const uint32_t n = (Wo - ow < 64u) ? (Wo - ow) : 64u;
                HVX_Vector a = x1e_hvx_load_part_f16(r0 + ow, n);
                HVX_Vector b = x1e_hvx_load_part_f16(r1 + ow, n);
                HVX_Vector r;
                if (p->is_max) {
                    r = Q6_Vhf_vmax_VhfVhf(a, b);
                } else {
                    HVX_VectorPair m0 = Q6_Wqf32_vmpy_VhfVhf(a, v_half);
                    HVX_VectorPair m1 = Q6_Wqf32_vmpy_VhfVhf(b, v_half);
                    r = qf32_even_odd_to_f16(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(m0), Q6_V_lo_W(m1)),
                                             Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(m0), Q6_V_hi_W(m1)));
                }
                if (p->act != X1E_NPU_ACT_NONE) r = hmx_vec_add_bias_act_f16_n(r, v_zero, 0u, p->act, n);
                if (n == 64u) hvx_storeu_f16_unaligned(orow + ow, r);
                else x1e_hvx_store_part_f16(orow + ow, r, n);
            }
            continue;
        }
        /* KW == 2, sw == 1, pw in {0, 1} */
        const HVX_Vector v_oob = p->is_max ? v_ninf : v_zero;
        for (uint32_t ow = 0u; ow < Wo; ow += 64u) {
            const uint32_t n = (Wo - ow < 64u) ? (Wo - ow) : 64u;
            HVX_Vector aL, aR, bL, bR;
            if (p->pw == 0u) {
                aL = x1e_hvx_load_part_f16(r0 + ow, n);
                bL = x1e_hvx_load_part_f16(r1 + ow, n);
                const uint32_t nr = (ow + 1u + n <= Wi) ? n : ((Wi > ow + 1u) ? (Wi - ow - 1u) : 0u);
                aR = x1e_hvx_load_part_f16(r0 + ow + 1u, nr);
                bR = x1e_hvx_load_part_f16(r1 + ow + 1u, nr);
            } else {
                if (ow == 0u) {
                    const uint32_t nl = (n > 1u) ? ((n - 1u < Wi) ? (n - 1u) : Wi) : 0u;
                    aL = Q6_V_vlalign_VVR(x1e_hvx_load_part_f16(r0, nl), v_oob, 2u);
                    bL = Q6_V_vlalign_VVR(x1e_hvx_load_part_f16(r1, nl), v_oob, 2u);
                } else {
                    const uint32_t nl = (ow - 1u + n <= Wi) ? n : ((Wi > ow - 1u) ? (Wi - (ow - 1u)) : 0u);
                    aL = x1e_hvx_load_part_f16(r0 + ow - 1u, nl);
                    bL = x1e_hvx_load_part_f16(r1 + ow - 1u, nl);
                }
                const uint32_t nr = (ow + n <= Wi) ? n : ((Wi > ow) ? (Wi - ow) : 0u);
                aR = x1e_hvx_load_part_f16(r0 + ow, nr);
                bR = x1e_hvx_load_part_f16(r1 + ow, nr);
                if (nr < n && p->is_max) {
                    HVX_VectorPred qr = Q6_Q_vsetq_R(2u * nr);
                    aR = Q6_V_vmux_QVV(qr, aR, v_oob);
                    bR = Q6_V_vmux_QVV(qr, bR, v_oob);
                }
            }
            HVX_Vector r;
            if (p->is_max) {
                r = Q6_Vhf_vmax_VhfVhf(Q6_Vhf_vmax_VhfVhf(aL, aR), Q6_Vhf_vmax_VhfVhf(bL, bR));
            } else {
                HVX_VectorPair m0 = Q6_Wqf32_vmpy_VhfVhf(aL, v_quar);
                HVX_VectorPair m1 = Q6_Wqf32_vmpy_VhfVhf(aR, v_quar);
                HVX_VectorPair m2 = Q6_Wqf32_vmpy_VhfVhf(bL, v_quar);
                HVX_VectorPair m3 = Q6_Wqf32_vmpy_VhfVhf(bR, v_quar);
                HVX_Vector lo = Q6_Vqf32_vadd_Vqf32Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(m0), Q6_V_lo_W(m1)),
                                                        Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(m2), Q6_V_lo_W(m3)));
                HVX_Vector hi = Q6_Vqf32_vadd_Vqf32Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(m0), Q6_V_hi_W(m1)),
                                                        Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(m2), Q6_V_hi_W(m3)));
                r = qf32_even_odd_to_f16(lo, hi);
            }
            if (p->act != X1E_NPU_ACT_NONE) r = hmx_vec_add_bias_act_f16_n(r, v_zero, 0u, p->act, n);
            if (n == 64u) hvx_storeu_f16_unaligned(orow + ow, r);
            else x1e_hvx_store_part_f16(orow + ow, r, n);
        }
        if (p->pw == 1u && !p->is_max && Wi >= 1u) {
            float v0 = ((float)r0[0] + (float)r1[0]) * 0.5f;
            orow[0] = (__fp16)x1e_apply_act(v0, p->act);
            if (Wo > Wi) {
                float vl = ((float)r0[Wi - 1u] + (float)r1[Wi - 1u]) * 0.5f;
                orow[Wi] = (__fp16)x1e_apply_act(vl, p->act);
            }
        }
    }
}

/* 4-thread HVX LayerNorm / RMSNorm along contiguous last dim D (fp16) */
typedef struct {
    const __fp16 *in;
    const x1e_gtensor_resolved_t *tg, *tb;
    __fp16 *out;
    uint32_t R, D, is_layer, act;
    float eps;
    uint32_t tg_len, tb_len;
} x1e_layernorm_ctx_t;

static void x1e_layernorm_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_layernorm_ctx_t *p = (const x1e_layernorm_ctx_t *)vctx;
    const uint32_t D = p->D;
    const uint32_t chunk = (p->R + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < p->R) ? (r0 + chunk) : p->R;
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
    const HVX_Vector vzero = Q6_V_vzero();
    const __fp16 *gfp = (p->tg && p->tg->dtype == X1E_NPU_DTYPE_FP16) ? (const __fp16 *)p->tg->ptr : NULL;
    const __fp16 *bfp = (p->tb && p->tb->dtype == X1E_NPU_DTYPE_FP16) ? (const __fp16 *)p->tb->ptr : NULL;

    for (uint32_t r = r0; r < r1; ++r) {
        const __fp16 *row = p->in + (size_t)r * D;
        __fp16 *orow = p->out + (size_t)r * D;
        float mean = 0.0f;
        if (p->is_layer) {
            HVX_Vector acc_e = vzero, acc_o = vzero;
            for (uint32_t d = 0u; d < D; d += 64u) {
                const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
                HVX_Vector vx = x1e_hvx_load_part_f16(row + d, n);
                HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
                acc_e = Q6_Vqf32_vadd_Vqf32Vqf32(acc_e, Q6_V_lo_W(wx));
                acc_o = Q6_Vqf32_vadd_Vqf32Vqf32(acc_o, Q6_V_hi_W(wx));
            }
            float tmp[32] __attribute__((aligned(128)));
            *(HVX_Vector *)tmp = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(acc_e, acc_o));
            float sum = 0.0f;
            for (uint32_t i = 0u; i < 32u; ++i) sum += tmp[i];
            mean = sum / (float)D;
        }
        const HVX_Vector vmean_sf = Q6_V_vsplat_R(x1e_f32_to_u32(mean));
        HVX_Vector vac_e = vzero, vac_o = vzero;
        for (uint32_t d = 0u; d < D; d += 64u) {
            const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
            HVX_Vector vx = x1e_hvx_load_part_f16(row + d, n);
            HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
            HVX_Vector de = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), vmean_sf));
            HVX_Vector do_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), vmean_sf));
            if (n < 64u) {
                const uint32_t n_e = (n + 1u) >> 1;
                const uint32_t n_o = n >> 1;
                if (n_e < 32u) de = Q6_V_vmux_QVV(Q6_Q_vsetq_R(4u * n_e), de, vzero);
                if (n_o < 32u) do_ = Q6_V_vmux_QVV(Q6_Q_vsetq_R(4u * n_o), do_, vzero);
            }
            vac_e = Q6_Vqf32_vadd_Vqf32Vqf32(vac_e, Q6_Vqf32_vmpy_VsfVsf(de, de));
            vac_o = Q6_Vqf32_vadd_Vqf32Vqf32(vac_o, Q6_Vqf32_vmpy_VsfVsf(do_, do_));
        }
        float vtmp[32] __attribute__((aligned(128)));
        *(HVX_Vector *)vtmp = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(vac_e, vac_o));
        float var = 0.0f;
        for (uint32_t i = 0u; i < 32u; ++i) var += vtmp[i];
        const float inv_std = 1.0f / x1e_fast_sqrtf(var / (float)D + p->eps);
        const HVX_Vector vinv_sf = Q6_V_vsplat_R(x1e_f32_to_u32(inv_std));

        for (uint32_t d = 0u; d < D; d += 64u) {
            const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
            HVX_Vector vx = x1e_hvx_load_part_f16(row + d, n);
            HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
            HVX_Vector de = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), vmean_sf));
            HVX_Vector do_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), vmean_sf));
            HVX_Vector ne = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(de, vinv_sf));
            HVX_Vector no_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(do_, vinv_sf));
            if (gfp && p->tg_len >= D) {
                HVX_VectorPair wg = Q6_Wqf32_vmpy_VhfVhf(x1e_hvx_load_part_f16(gfp + d, n), v1);
                ne = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(ne, Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wg))));
                no_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(no_, Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wg))));
            }
            if (bfp && p->tb_len >= D) {
                HVX_VectorPair wb = Q6_Wqf32_vmpy_VhfVhf(x1e_hvx_load_part_f16(bfp + d, n), v1);
                ne = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_VsfVsf(ne, Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wb))));
                no_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_VsfVsf(no_, Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wb))));
            }
            HVX_Vector res = qf32_even_odd_to_f16(Q6_Vqf32_vadd_VsfVsf(ne, vzero), Q6_Vqf32_vadd_VsfVsf(no_, vzero));
            if (p->act != X1E_NPU_ACT_NONE) res = hmx_vec_add_bias_act_f16_n(res, vzero, 0u, p->act, n);
            if (n == 64u) hvx_storeu_f16_unaligned(orow + d, res);
            else x1e_hvx_store_part_f16(orow + d, res, n);
        }
    }
}

/* Exact 2x bilinear upsample, half-pixel centers (align_corners=0), NCHW fp16.
 * out[2k] = .75 t[k] + .25 t[k-1], out[2k+1] = .75 t[k] + .25 t[k+1] (edge-clamped), separable. */
#define X1E_RSZ2_MAXW 2048u
static uint16_t g_rsz2_row[4][64u + X1E_RSZ2_MAXW + 64u] __attribute__((aligned(128)));

typedef struct {
    const __fp16 *in;
    __fp16 *out;
    uint32_t planes, Hi, Wi;
} x1e_rsz2_ctx_t;

static inline HVX_Vector x1e_hvx_blend_f16(HVX_Vector a, HVX_Vector b) { /* .75a + .25b */
    HVX_VectorPair pa = Q6_Wqf32_vmpy_VhfVhf(a, Q6_V_vsplat_R(0x3A003A00u));
    HVX_VectorPair pb = Q6_Wqf32_vmpy_VhfVhf(b, Q6_V_vsplat_R(0x34003400u));
    return qf32_even_odd_to_f16(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(pa), Q6_V_lo_W(pb)),
                                Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(pa), Q6_V_hi_W(pb)));
}

static void x1e_rsz2_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_rsz2_ctx_t *p = (const x1e_rsz2_ctx_t *)vctx;
    const uint32_t Hi = p->Hi, Wi = p->Wi, Ho = Hi * 2u, Wo = Wi * 2u;
    if (Wi <= 63u && Wi > 0u) {
        const uint32_t items = p->planes * Hi;
        const uint32_t chunk = (items + nt - 1u) / nt;
        const uint32_t it0 = tid * chunk;
        const uint32_t it1 = (it0 + chunk < items) ? (it0 + chunk) : items;
        const HVX_VectorPred q_left = Q6_Q_vsetq_R(2u);
        const HVX_VectorPred q_right = (Wi > 1u) ? Q6_Q_vsetq_R(2u * (Wi - 1u)) : Q6_Q_vsetq_R(0u);
        for (uint32_t it = it0; it < it1; ++it) {
            const uint32_t pl = it / Hi, k = it % Hi;
            const __fp16 *pin = p->in + (size_t)pl * Hi * Wi;
            const __fp16 *ra = pin + (size_t)k * Wi;
            const HVX_Vector vk = x1e_hvx_load_part_f16(ra, Wi);
            const HVX_Vector vp = (k > 0u) ? x1e_hvx_load_part_f16(ra - Wi, Wi) : vk;
            const HVX_Vector vn = (k + 1u < Hi) ? x1e_hvx_load_part_f16(ra + Wi, Wi) : vk;
            __fp16 *orow = p->out + ((size_t)pl * Ho + (size_t)k * 2u) * Wo;
            for (uint32_t pass = 0u; pass < 2u; ++pass) {
                HVX_Vector A = x1e_hvx_blend_f16(vk, pass ? vn : vp);
                HVX_Vector L = Q6_V_vmux_QVV(q_left, A, Q6_V_vlalign_VVR(A, A, 2u));
                HVX_Vector R = Q6_V_vmux_QVV(q_right, Q6_V_valign_VVR(A, A, 2u), A);
                HVX_VectorPair eo = Q6_W_vshuff_VVR(x1e_hvx_blend_f16(A, R), x1e_hvx_blend_f16(A, L), -2);
                __fp16 *od = orow + (pass ? Wo : 0u);
                if (Wi > 32u) {
                    hvx_storeu_f16_unaligned(od, Q6_V_lo_W(eo));
                    x1e_hvx_store_part_f16(od + 64, Q6_V_hi_W(eo), 2u * Wi - 64u);
                } else {
                    x1e_hvx_store_part_f16(od, Q6_V_lo_W(eo), 2u * Wi);
                }
            }
        }
        return;
    }
    uint16_t *tb = g_rsz2_row[tid & 3u];
    __fp16 *t = (__fp16 *)(tb + 64u);
    const uint32_t items = p->planes * Ho;
    const uint32_t chunk = (items + nt - 1u) / nt;
    const uint32_t it0 = tid * chunk;
    const uint32_t it1 = (it0 + chunk < items) ? (it0 + chunk) : items;
    for (uint32_t it = it0; it < it1; ++it) {
        const uint32_t pl = it / Ho, oh = it % Ho;
        const uint32_t k = oh >> 1;
        const uint32_t kn = (oh & 1u) ? ((k + 1u < Hi) ? k + 1u : k) : (k ? k - 1u : 0u);
        const __fp16 *ra = p->in + ((size_t)pl * Hi + k) * Wi;
        const __fp16 *rb = p->in + ((size_t)pl * Hi + kn) * Wi;
        for (uint32_t j = 0u; j < Wi; j += 64u) {
            const uint32_t n = (Wi - j < 64u) ? (Wi - j) : 64u;
            HVX_Vector v = x1e_hvx_blend_f16(x1e_hvx_load_part_f16(ra + j, n), x1e_hvx_load_part_f16(rb + j, n));
            *(HVX_Vector *)(t + j) = v; /* t is 128B aligned, buffer has >= 64 elements of slack */
        }
        tb[63] = tb[64];                     /* left clamp  t[-1] = t[0]    */
        tb[64u + Wi] = tb[64u + Wi - 1u];    /* right clamp t[Wi] = t[Wi-1] */
        __fp16 *orow = p->out + ((size_t)pl * Ho + oh) * Wo;
        for (uint32_t j = 0u; j < Wi; j += 64u) {
            const uint32_t n = (Wi - j < 64u) ? (Wi - j) : 64u;
            HVX_Vector A = *(const HVX_Vector *)(t + j);
            HVX_Vector L = hvx_loadu_masked_f16(t + j - 1, 64u);
            HVX_Vector R = hvx_loadu_masked_f16(t + j + 1, 64u);
            HVX_VectorPair eo = Q6_W_vshuff_VVR(x1e_hvx_blend_f16(A, R), x1e_hvx_blend_f16(A, L), -2);
            __fp16 *od = orow + 2u * j;
            if (n == 64u) {
                hvx_storeu_f16_unaligned(od, Q6_V_lo_W(eo));
                hvx_storeu_f16_unaligned(od + 64, Q6_V_hi_W(eo));
            } else if (n > 32u) {
                hvx_storeu_f16_unaligned(od, Q6_V_lo_W(eo));
                x1e_hvx_store_part_f16(od + 64, Q6_V_hi_W(eo), 2u * n - 64u);
            } else {
                x1e_hvx_store_part_f16(od, Q6_V_lo_W(eo), 2u * n);
            }
        }
    }
}

/* 2x2 stride-2 pad-0 NCHW fp16 pool (max or avg): one output row per item */
typedef struct {
    const __fp16 *in;
    __fp16       *out;
    uint32_t      planes, Hi, Wi, Ho, Wo, is_max, act;
} x1e_pool22_ctx_t;

static void x1e_pool22_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_pool22_ctx_t *p = (const x1e_pool22_ctx_t *)vctx;
    const uint32_t items = p->planes * p->Ho;
    const uint32_t chunk = (items + nt - 1u) / nt;
    const uint32_t it0 = tid * chunk;
    const uint32_t it1 = (it0 + chunk < items) ? (it0 + chunk) : items;
    const HVX_Vector vq = Q6_V_vsplat_R(0x34003400u); /* 0.25 */
    for (uint32_t it = it0; it < it1; ++it) {
        const uint32_t pl = it / p->Ho, oh = it - pl * p->Ho;
        const __fp16 *r0 = p->in + ((size_t)pl * p->Hi + 2u * oh) * p->Wi;
        const __fp16 *r1 = r0 + p->Wi;
        __fp16 *orow = p->out + ((size_t)pl * p->Ho + oh) * p->Wo;
        for (uint32_t ow = 0u; ow < p->Wo; ow += 64u) {
            const uint32_t n = (p->Wo - ow < 64u) ? (p->Wo - ow) : 64u;
            const uint32_t span = 2u * n;
            const uint32_t c0 = (span > 64u) ? 64u : span;
            const HVX_Vector a0 = x1e_ld_span_f16(r0 + 2u * ow, c0);
            const HVX_Vector b0 = x1e_ld_span_f16(r1 + 2u * ow, c0);
            const HVX_Vector a1 = (span > 64u) ? x1e_ld_span_f16(r0 + 2u * ow + 64u, span - 64u) : a0;
            const HVX_Vector b1 = (span > 64u) ? x1e_ld_span_f16(r1 + 2u * ow + 64u, span - 64u) : b0;
            const HVX_VectorPair da = Q6_W_vdeal_VVR(a1, a0, -2);
            const HVX_VectorPair db = Q6_W_vdeal_VVR(b1, b0, -2);
            HVX_Vector r;
            if (p->is_max) {
                r = Q6_Vhf_vmax_VhfVhf(Q6_Vhf_vmax_VhfVhf(Q6_V_lo_W(da), Q6_V_hi_W(da)),
                                       Q6_Vhf_vmax_VhfVhf(Q6_V_lo_W(db), Q6_V_hi_W(db)));
            } else {
                const HVX_VectorPair m0 = Q6_Wqf32_vmpy_VhfVhf(Q6_V_lo_W(da), vq);
                const HVX_VectorPair m1 = Q6_Wqf32_vmpy_VhfVhf(Q6_V_hi_W(da), vq);
                const HVX_VectorPair m2 = Q6_Wqf32_vmpy_VhfVhf(Q6_V_lo_W(db), vq);
                const HVX_VectorPair m3 = Q6_Wqf32_vmpy_VhfVhf(Q6_V_hi_W(db), vq);
                HVX_Vector lo = Q6_Vqf32_vadd_Vqf32Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(m0), Q6_V_lo_W(m1)),
                                                        Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(m2), Q6_V_lo_W(m3)));
                HVX_Vector hi = Q6_Vqf32_vadd_Vqf32Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(m0), Q6_V_hi_W(m1)),
                                                        Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_hi_W(m2), Q6_V_hi_W(m3)));
                r = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(hi, lo));
            }
            if (p->act != X1E_NPU_ACT_NONE) r = hmx_vec_add_bias_act_f16(r, Q6_V_vzero(), 0u, p->act);
            if (n == 64u) hvx_storeu_f16_unaligned(orow + ow, r);
            else x1e_hvx_store_part_f16(orow + ow, r, n);
        }
    }
}

/* fp16 sum/mean over contiguous rows (inner == 1): out[o] = reduce(in[o*red .. o*red+red)) */
typedef struct {
    const __fp16 *in;
    const x1e_gtensor_resolved_t *to;
    uint32_t outer, red, mean;
} x1e_rsum_ctx_t;

static void x1e_rsum_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_rsum_ctx_t *p = (const x1e_rsum_ctx_t *)vctx;
    const uint32_t chunk = (p->outer + nt - 1u) / nt;
    const uint32_t o0 = tid * chunk;
    const uint32_t o1 = (o0 + chunk < p->outer) ? (o0 + chunk) : p->outer;
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
    const HVX_Vector vzero = Q6_V_vzero();
    for (uint32_t o = o0; o < o1; ++o) {
        const __fp16 *row = p->in + (size_t)o * p->red;
        HVX_Vector acc_lo = vzero, acc_hi = vzero;
        for (uint32_t k = 0u; k < p->red; k += 64u) {
            const uint32_t n = (p->red - k < 64u) ? (p->red - k) : 64u;
            HVX_Vector v = x1e_ld_span_f16(row + k, n);
            if (n < 64u) v = Q6_V_vmux_QVV(Q6_Q_vsetq_R(2u * n), v, vzero);
            const HVX_VectorPair w = Q6_Wqf32_vmpy_VhfVhf(v, v1);
            acc_lo = Q6_Vqf32_vadd_Vqf32Vqf32(acc_lo, Q6_V_lo_W(w));
            acc_hi = Q6_Vqf32_vadd_Vqf32Vqf32(acc_hi, Q6_V_hi_W(w));
        }
        float tmp[32] __attribute__((aligned(128)));
        *(HVX_Vector *)tmp = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(acc_lo, acc_hi));
        float sum = 0.0f;
        for (uint32_t i = 0u; i < 32u; ++i) sum += tmp[i];
        if (p->mean) sum /= (float)p->red;
        x1e_write_val(p->to, o, sum);
    }
}

/* 4-thread HVX 128B memcpy (src/dst may be DDR or VTCM, any alignment) */
static void x1e_memcpy_4t_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const hmx_copy_4t_ctx_t *p = (const hmx_copy_4t_ctx_t *)vctx;
    const size_t chunk = (((p->bytes + nt - 1u) / nt) + 127u) & ~(size_t)127u;
    const size_t off = (size_t)tid * chunk;
    if (off >= p->bytes) return;
    const size_t len = (p->bytes - off < chunk) ? (p->bytes - off) : chunk;
    const uint8_t *s = p->src + off;
    uint8_t *d = p->dst + off;
    size_t i = 0u;
    for (; i + 128u <= len; i += 128u) {
        HVX_Vector v = *(const HVX_UVector *)(s + i);
        *(HVX_UVector *)(d + i) = v;
    }
    if (i < len) __builtin_memcpy(d + i, s + i, len - i);
}

/* Softmax over arbitrary axis: [outer, D, inner] */
typedef struct {
    const x1e_gtensor_resolved_t *ti, *to;
    uint32_t D, R, inner;
} x1e_softmax_ctx_t;

static void x1e_softmax_axis_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_softmax_ctx_t *p = (const x1e_softmax_ctx_t *)vctx;
    const uint32_t outer = p->R, D = p->D, inner = p->inner;
    const uint32_t blks_per_o = (inner + 63u) >> 6;
    const uint32_t tot_items = outer * blks_per_o;
    const uint32_t chunk = (tot_items + nt - 1u) / nt;
    const uint32_t s0 = tid * chunk;
    const uint32_t s1 = (s0 + chunk < tot_items) ? (s0 + chunk) : tot_items;
    const __fp16 *src = (const __fp16 *)p->ti->ptr;
    __fp16 *dst = (__fp16 *)p->to->ptr;
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
    const HVX_Vector v1f = Q6_V_vsplat_R(f32_to_u32(1.0f));

    for (uint32_t it = s0; it < s1; ++it) {
        const uint32_t o = it / blks_per_o;
        const uint32_t blk = it - o * blks_per_o;
        const uint32_t off = blk * 64u;
        const uint32_t n = (inner - off < 64u) ? (inner - off) : 64u;
        const size_t base = (size_t)o * D * inner + off;

        HVX_Vector vmax = x1e_ld_span_f16(src + base, n);
        for (uint32_t d = 1u; d < D; ++d) {
            HVX_Vector vx = x1e_ld_span_f16(src + base + (size_t)d * inner, n);
            vmax = Q6_Vhf_vmax_VhfVhf(vmax, vx);
        }
        HVX_VectorPair wmax = Q6_Wqf32_vmpy_VhfVhf(vmax, v1);
        HVX_Vector smax_e = Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wmax));
        HVX_Vector smax_o = Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wmax));

        HVX_Vector sum_e = Q6_V_vzero(), sum_o = Q6_V_vzero();
        for (uint32_t d = 0u; d < D; ++d) {
            HVX_Vector vx = x1e_ld_span_f16(src + base + (size_t)d * inner, n);
            HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
            HVX_Vector de = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), smax_e));
            HVX_Vector do_ = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), smax_o));
            HVX_Vector ee = x1e_hvx_exp_sf(de);
            HVX_Vector eo = x1e_hvx_exp_sf(do_);
            sum_e = Q6_Vqf32_vadd_Vqf32Vqf32(sum_e, Q6_Vqf32_vmpy_VsfVsf(ee, v1f));
            sum_o = Q6_Vqf32_vadd_Vqf32Vqf32(sum_o, Q6_Vqf32_vmpy_VsfVsf(eo, v1f));
        }
        HVX_Vector inv_e = x1e_hvx_rcp_sf(Q6_Vsf_equals_Vqf32(sum_e));
        HVX_Vector inv_o = x1e_hvx_rcp_sf(Q6_Vsf_equals_Vqf32(sum_o));
        for (uint32_t d = 0u; d < D; ++d) {
            HVX_Vector vx = x1e_ld_span_f16(src + base + (size_t)d * inner, n);
            HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
            HVX_Vector ee = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), smax_e)));
            HVX_Vector eo = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), smax_o)));
            HVX_Vector res = qf32_even_odd_to_f16(Q6_Vqf32_vmpy_VsfVsf(ee, inv_e), Q6_Vqf32_vmpy_VsfVsf(eo, inv_o));
            if (n == 64u) hvx_storeu_f16_unaligned(dst + base + (size_t)d * inner, res);
            else x1e_vstoreu_bytes(dst + base + (size_t)d * inner, res, n * 2u);
        }
    }
}

static void x1e_softmax_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_softmax_ctx_t *p = (const x1e_softmax_ctx_t *)vctx;
    const uint32_t chunk = (p->R + nt - 1u) / nt;
    const uint32_t r0 = tid * chunk;
    const uint32_t r1 = (r0 + chunk < p->R) ? (r0 + chunk) : p->R;
    const uint32_t D = p->D;
    if (D <= 64u && p->ti->dtype == X1E_NPU_DTYPE_FP16 && p->to->dtype == X1E_NPU_DTYPE_FP16) {
        const uint16_t *src = (const uint16_t *)p->ti->ptr;
        uint16_t *dst = (uint16_t *)p->to->ptr;
        float ev[64];
        for (uint32_t r = r0; r < r1; ++r) {
            const uint16_t *x = src + (size_t)r * D;
            float mx = x1e_h2f(x[0]);
            for (uint32_t d = 0u; d < D; ++d) { ev[d] = x1e_h2f(x[d]); if (ev[d] > mx) mx = ev[d]; }
            float sum = 0.0f;
            for (uint32_t d = 0u; d < D; ++d) { ev[d] = x1e_fast_expf(ev[d] - mx); sum += ev[d]; }
            const float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
            uint16_t *y = dst + (size_t)r * D;
            for (uint32_t d = 0u; d < D; ++d) y[d] = x1e_f2h(ev[d] * inv);
        }
        return;
    }
    if (D > 64u && p->ti->dtype == X1E_NPU_DTYPE_FP16 && p->to->dtype == X1E_NPU_DTYPE_FP16) {
        /* 3-pass streaming HVX softmax for arbitrary D > 64 (zero large stack arrays) */
        const __fp16 *src = (const __fp16 *)p->ti->ptr;
        __fp16 *dst = (__fp16 *)p->to->ptr;
        const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
        const HVX_Vector v1f = Q6_V_vsplat_R(x1e_f32_to_u32(1.0f));
        const HVX_Vector v_ninf = Q6_V_vsplat_R(0xFBFFFBFFu);
        const HVX_Vector vzero = Q6_V_vzero();
        for (uint32_t r = r0; r < r1; ++r) {
            const __fp16 *x = src + (size_t)r * D;
            __fp16 *y = dst + (size_t)r * D;

            HVX_Vector vmax = v_ninf;
            for (uint32_t d = 0u; d < D; d += 64u) {
                const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
                HVX_Vector vx = x1e_hvx_load_part_f16(x + d, n);
                if (n < 64u) vx = Q6_V_vmux_QVV(Q6_Q_vsetq_R(2u * n), vx, v_ninf);
                vmax = Q6_Vhf_vmax_VhfVhf(vmax, vx);
            }
            __fp16 mx_buf[64] __attribute__((aligned(128)));
            *(HVX_Vector *)mx_buf = vmax;
            float mx = (float)mx_buf[0];
            for (uint32_t i = 1u; i < 64u; ++i) {
                float v = (float)mx_buf[i];
                if (v > mx) mx = v;
            }
            const HVX_Vector vsmax = Q6_V_vsplat_R(x1e_f32_to_u32(mx));

            HVX_Vector sum_e = vzero, sum_o = vzero;
            float tail_sum = 0.0f;
            for (uint32_t d = 0u; d < D; d += 64u) {
                const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
                HVX_Vector vx = x1e_hvx_load_part_f16(x + d, n);
                HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
                HVX_Vector ee = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), vsmax)));
                HVX_Vector eo = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), vsmax)));
                if (n == 64u) {
                    sum_e = Q6_Vqf32_vadd_Vqf32Vqf32(sum_e, Q6_Vqf32_vmpy_VsfVsf(ee, v1f));
                    sum_o = Q6_Vqf32_vadd_Vqf32Vqf32(sum_o, Q6_Vqf32_vmpy_VsfVsf(eo, v1f));
                } else {
                    float eb[32] __attribute__((aligned(128))), ob[32] __attribute__((aligned(128)));
                    *(HVX_Vector *)eb = ee;
                    *(HVX_Vector *)ob = eo;
                    for (uint32_t i = 0u; i < n; ++i) tail_sum += (i & 1u) ? ob[i >> 1] : eb[i >> 1];
                }
            }
            float stmp[32] __attribute__((aligned(128)));
            *(HVX_Vector *)stmp = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vqf32(sum_e, sum_o));
            float sum = tail_sum;
            for (uint32_t i = 0u; i < 32u; ++i) sum += stmp[i];
            const float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
            const HVX_Vector vinv = Q6_V_vsplat_R(x1e_f32_to_u32(inv));

            for (uint32_t d = 0u; d < D; d += 64u) {
                const uint32_t n = (D - d < 64u) ? (D - d) : 64u;
                HVX_Vector vx = x1e_hvx_load_part_f16(x + d, n);
                HVX_VectorPair wx = Q6_Wqf32_vmpy_VhfVhf(vx, v1);
                HVX_Vector ee = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(wx)), vsmax)));
                HVX_Vector eo = x1e_hvx_exp_sf(Q6_Vsf_equals_Vqf32(Q6_Vqf32_vsub_VsfVsf(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(wx)), vsmax)));
                HVX_Vector res = qf32_even_odd_to_f16(Q6_Vqf32_vmpy_VsfVsf(ee, vinv), Q6_Vqf32_vmpy_VsfVsf(eo, vinv));
                if (n == 64u) hvx_storeu_f16_unaligned(y + d, res);
                else x1e_hvx_store_part_f16(y + d, res, n);
            }
        }
        return;
    }
    for (uint32_t r = r0; r < r1; ++r) {
        const uint32_t base = r * D;
        float mx = x1e_read_val(p->ti, base);
        for (uint32_t d = 1u; d < D; ++d) {
            float v = x1e_read_val(p->ti, base + d);
            if (v > mx) mx = v;
        }
        float sum = 0.0f;
        for (uint32_t d = 0u; d < D; ++d) {
            float e = x1e_fast_expf(x1e_read_val(p->ti, base + d) - mx);
            x1e_write_val(p->to, base + d, e);
            sum += e;
        }
        const float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
        for (uint32_t d = 0u; d < D; ++d) x1e_write_val(p->to, base + d, x1e_read_val(p->to, base + d) * inv);
    }
}

/* Generic 4-D transpose, split over the outermost two source dims */
typedef struct {
    const x1e_gtensor_resolved_t *ti, *to;
    uint32_t d[4], perm[4], os[4];
} x1e_transpose_ctx_t;

static void x1e_transpose_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_transpose_ctx_t *p = (const x1e_transpose_ctx_t *)vctx;
    uint32_t ost[4];
    for (int k = 0; k < 4; ++k) ost[p->perm[k]] = p->os[k]; /* dest stride per source axis */
    const uint32_t d0 = p->d[0], d1 = p->d[1], d2 = p->d[2], d3 = p->d[3];
    const int is_f16 = (p->to->dtype == X1E_NPU_DTYPE_FP16 && p->ti->dtype == X1E_NPU_DTYPE_FP16);

    /* Fast Path 1: inner dim d3 stays contiguous (ost[3] == 1, e.g. perm=[0,2,1,3]) */
    if (is_f16 && ost[3] == 1u) {
        const uint32_t rows = d0 * d1 * d2;
        const uint32_t chunk = (rows + nt - 1u) / nt;
        const uint32_t r0 = tid * chunk;
        const uint32_t r1 = (r0 + chunk < rows) ? (r0 + chunk) : rows;
        const __fp16 *sbase = (const __fp16 *)p->ti->ptr;
        __fp16 *dbase = (__fp16 *)p->to->ptr;
        for (uint32_t r = r0; r < r1; ++r) {
            const uint32_t a = r / d2, i2 = r - a * d2;
            const uint32_t i0 = a / d1, i1 = a - i0 * d1;
            const __fp16 *sr = sbase + (size_t)r * d3;
            __fp16 *dr = dbase + i0 * ost[0] + i1 * ost[1] + i2 * ost[2];
            __builtin_memcpy(dr, sr, (size_t)d3 * 2u);
        }
        return;
    }

    /* Fast Path 2: 2D matrix transpose [S, R, C] -> [S, C, R] in fp16 via 4-thread HVX 64x32 vshuff+vdeal */
    uint32_t slices = 0u, R2 = 0u, C2 = 0u;
    if (is_f16) {
        if (p->perm[0] == 0u && p->perm[1] == 1u && p->perm[2] == 3u && p->perm[3] == 2u) {
            slices = d0 * d1; R2 = d2; C2 = d3;
        } else if (d2 == 1u && p->perm[0] == 0u && p->perm[1] == 2u && p->perm[2] == 3u && p->perm[3] == 1u) {
            slices = d0; R2 = d1; C2 = d3;
        } else if (d1 == 1u && p->perm[0] == 0u && p->perm[1] == 3u && p->perm[2] == 1u && p->perm[3] == 2u) {
            slices = d0; R2 = d2; C2 = d3;
        }
    }
    if (slices > 0u) {
        const uint32_t n_rb = (R2 + 63u) >> 6;
        const uint32_t n_cb = (C2 + 31u) >> 5;
        const uint32_t tot_blk = slices * n_rb * n_cb;
        const HVX_Vector vzero = Q6_V_vzero();
        const __fp16 *sbase = (const __fp16 *)p->ti->ptr;
        __fp16 *dbase = (__fp16 *)p->to->ptr;
        for (uint32_t blk = tid; blk < tot_blk; blk += nt) {
            const uint32_t s = blk / (n_rb * n_cb);
            const uint32_t rem = blk - s * (n_rb * n_cb);
            const uint32_t rb = rem / n_cb, cb = rem - rb * n_cb;
            const uint32_t r0 = rb * 64u, c0 = cb * 32u;
            const uint32_t r_cur = (R2 - r0 < 64u) ? (R2 - r0) : 64u;
            const uint32_t c_cur = (C2 - c0 < 32u) ? (C2 - c0) : 32u;
            const __fp16 *sptr = sbase + (size_t)s * R2 * C2 + (size_t)r0 * C2 + c0;
            __fp16 *dptr = dbase + (size_t)s * C2 * R2 + (size_t)c0 * R2 + r0;

            HVX_Vector t0[16], t1[16];
            const uint32_t r0_cur = (r_cur > 32u) ? 32u : r_cur;
            const uint32_t r1_cur = (r_cur > 32u) ? (r_cur - 32u) : 0u;
            hmx_trans_32x64_pair(t0, NULL, sptr, C2, r0_cur, c_cur);
            if (r1_cur > 0u) {
                hmx_trans_32x64_pair(t1, NULL, sptr + (size_t)32u * C2, C2, r1_cur, c_cur);
            } else {
                for (uint32_t k = 0u; k < 16u; ++k) t1[k] = vzero;
            }
            for (uint32_t rp = 0u; rp < 16u && 2u * rp < c_cur; ++rp) {
                const HVX_VectorPair d = Q6_W_vdeal_VVR(t1[rp], t0[rp], -2);
                const HVX_Vector ro0 = Q6_V_lo_W(d);
                const HVX_Vector ro1 = Q6_V_hi_W(d);
                __fp16 *dr0 = dptr + (size_t)(2u * rp) * R2;
                if (r_cur == 64u) hvx_storeu_f16_unaligned(dr0, ro0);
                else x1e_hvx_store_part_f16(dr0, ro0, r_cur);
                if (2u * rp + 1u < c_cur) {
                    __fp16 *dr1 = dr0 + R2;
                    if (r_cur == 64u) hvx_storeu_f16_unaligned(dr1, ro1);
                    else x1e_hvx_store_part_f16(dr1, ro1, r_cur);
                }
            }
        }
        return;
    }

    const uint32_t outer = d0 * d1;
    const uint32_t chunk = (outer + nt - 1u) / nt;
    const uint32_t a0 = tid * chunk;
    const uint32_t a1 = (a0 + chunk < outer) ? (a0 + chunk) : outer;
    for (uint32_t a = a0; a < a1; ++a) {
        const uint32_t i0 = a / d1, i1 = a - i0 * d1;
        uint32_t si = a * d2 * d3;
        const uint32_t db = i0 * ost[0] + i1 * ost[1];
        for (uint32_t i2 = 0u; i2 < d2; ++i2) {
            uint32_t di = db + i2 * ost[2];
            if (is_f16) {
                const uint16_t *s16 = (const uint16_t *)p->ti->ptr + si;
                uint16_t *d16 = (uint16_t *)p->to->ptr + di;
                for (uint32_t i3 = 0u; i3 < d3; ++i3) d16[(size_t)i3 * ost[3]] = s16[i3];
                si += d3;
                continue;
            }
            for (uint32_t i3 = 0u; i3 < d3; ++i3, ++si, di += ost[3]) x1e_copy_elem(p->to, di, p->ti, si);
        }
    }
}

static uint16_t g_u8_to_f16[256];
static uint32_t g_u8_to_f16_ready;

static x1e_gtensor_resolved_t g_exec_rt[1024];
static uint8_t g_exec_written[1024];

typedef struct {
    const uint8_t *src;
    uint16_t      *dst16;
    uint32_t       H, W, bpr;
} x1e_bgra2nchw_ctx_t;

static void x1e_bgra2nchw_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_bgra2nchw_ctx_t *p = (const x1e_bgra2nchw_ctx_t *)vctx;
    const uint32_t H = p->H, W = p->W, bpr = p->bpr;
    const size_t HW = (size_t)H * W;
    const uint32_t chunk = (H + nt - 1u) / nt;
    const uint32_t y0 = tid * chunk;
    const uint32_t y1 = (y0 + chunk < H) ? (y0 + chunk) : H;
    const HVX_Vector vmask = Q6_V_vsplat_R(0x00FF00FFu);

    for (uint32_t y = y0; y < y1; ++y) {
        const uint8_t *row = p->src + (size_t)y * bpr;
        const size_t yoff = (size_t)y * W;
        uint32_t x = 0u;
        for (; x + 64u <= W; x += 64u) {
            HVX_Vector v0 = *(const HVX_UVector *)(row + (size_t)x * 4u);
            HVX_Vector v1 = *(const HVX_UVector *)(row + (size_t)x * 4u + 128u);
            HVX_VectorPair d = Q6_W_vdeal_VVR(v1, v0, -2);
            HVX_Vector bg = Q6_V_lo_W(d);
            HVX_Vector ra = Q6_V_hi_W(d);
            HVX_Vector b_u16 = Q6_V_vand_VV(bg, vmask);
            HVX_Vector g_u16 = Q6_Vuh_vlsr_VuhR(bg, 8);
            HVX_Vector r_u16 = Q6_V_vand_VV(ra, vmask);
            HVX_Vector a_u16 = Q6_Vuh_vlsr_VuhR(ra, 8);
            HVX_Vector b_f16 = Q6_Vhf_equals_Vh(b_u16);
            HVX_Vector g_f16 = Q6_Vhf_equals_Vh(g_u16);
            HVX_Vector r_f16 = Q6_Vhf_equals_Vh(r_u16);
            HVX_Vector a_f16 = Q6_Vhf_equals_Vh(a_u16);
            const size_t px = yoff + x;
            hvx_storeu_f16_unaligned((__fp16 *)(p->dst16 + 0u * HW + px), b_f16);
            hvx_storeu_f16_unaligned((__fp16 *)(p->dst16 + 1u * HW + px), g_f16);
            hvx_storeu_f16_unaligned((__fp16 *)(p->dst16 + 2u * HW + px), r_f16);
            hvx_storeu_f16_unaligned((__fp16 *)(p->dst16 + 3u * HW + px), a_f16);
        }
        for (; x < W; ++x) {
            const size_t px = yoff + x;
            const uint8_t *q = row + (size_t)x * 4u;
            p->dst16[0u * HW + px] = g_u8_to_f16[q[0]];
            p->dst16[1u * HW + px] = g_u8_to_f16[q[1]];
            p->dst16[2u * HW + px] = g_u8_to_f16[q[2]];
            p->dst16[3u * HW + px] = g_u8_to_f16[q[3]];
        }
    }
}

static __attribute__((noinline)) void x1e_op_bgra8_to_nchw_f16(const x1e_npu_graph_op_t *op,
                                                                 const x1e_gtensor_resolved_t *ti,
                                                                 uint32_t ti_buf_len,
                                                                 const x1e_gtensor_resolved_t *to,
                                                                 x1e_pool_run_fn_t pool_run_fn) {
    const uint32_t H = op->p[0], W = op->p[1];
    uint32_t bpr = op->p[2];
    const uint32_t raw_bpr = W * 4u;
    if (bpr == 0u && H > 0u && W > 0u) {
        const uint32_t row_align64 = (raw_bpr + 63u) & ~63u;
        if (raw_bpr != row_align64 && ti_buf_len >= (size_t)H * row_align64) bpr = row_align64;
        else bpr = raw_bpr;
    }
    if (bpr < raw_bpr || H == 0u || W == 0u) return;
    if (ti_buf_len < (size_t)(H - 1u) * bpr + raw_bpr) return;
    if (to->byte_size < (size_t)4u * H * W * 2u) return;
    const uint8_t *src = (const uint8_t *)ti->ptr;
    uint16_t *dst16 = (uint16_t *)to->ptr;
    if (!g_u8_to_f16_ready) {
        for (uint32_t i = 0u; i < 256u; ++i) g_u8_to_f16[i] = x1e_f2h((float)i);
        g_u8_to_f16_ready = 1u;
    }
    x1e_bgra2nchw_ctx_t ctx = { src, dst16, H, W, bpr };
    pool_run_fn((H >= 8u) ? 4u : 1u, x1e_bgra2nchw_worker, &ctx);
}

/* 4-thread HVX Wqf32 1D depthwise conv (KH=1, H_in=1, H_out=1, groups=C_in=C_out, sw=1) */
typedef struct {
    const __fp16 *in;
    const __fp16 *wt;
    const __fp16 *bias;
    __fp16       *out;
    uint32_t      Nb, C, Wi, Wo, KW, KW_stride, pw, act;
} x1e_dwconv1d_ctx_t;

static void x1e_dwconv1d_worker(uint32_t tid, uint32_t nt, void *vctx) {
    const x1e_dwconv1d_ctx_t *p = (const x1e_dwconv1d_ctx_t *)vctx;
    const uint32_t items = p->Nb * p->C;
    const uint32_t chunk = (items + nt - 1u) / nt;
    const uint32_t it0 = tid * chunk;
    const uint32_t it1 = (it0 + chunk < items) ? (it0 + chunk) : items;
    const HVX_Vector v1 = Q6_V_vsplat_R(0x3C003C00u);
    const HVX_Vector vzero = Q6_V_vzero();
    for (uint32_t it = it0; it < it1; ++it) {
        const uint32_t nb = it / p->C, c = it - nb * p->C;
        const __fp16 *xrow = p->in + ((size_t)nb * p->C + c) * p->Wi;
        __fp16 *orow = p->out + ((size_t)nb * p->C + c) * p->Wo;
        const __fp16 *wrow = p->wt + (size_t)c * p->KW_stride;
        HVX_Vector b_lo = vzero, b_hi = vzero;
        if (p->bias) {
            uint16_t bu;
            __builtin_memcpy(&bu, &p->bias[c], 2u);
            HVX_Vector vb = Q6_V_vsplat_R(((uint32_t)bu << 16) | bu);
            HVX_VectorPair bp = Q6_Wqf32_vmpy_VhfVhf(vb, v1);
            b_lo = Q6_V_lo_W(bp);
            b_hi = Q6_V_hi_W(bp);
        }
        const uint32_t use_lbuf = (p->Wi + 2u * p->pw + 128u <= 1024u && p->KW <= 65u) ? 1u : 0u;
        __fp16 lbuf[1024] __attribute__((aligned(128)));
        if (use_lbuf) {
            const uint32_t zpre = (p->pw + 63u) & ~63u;
            for (uint32_t z = 0u; z < zpre; z += 64u) *(HVX_Vector *)(lbuf + z) = vzero;
            __builtin_memcpy(lbuf + p->pw, xrow, (size_t)p->Wi * 2u);
            const uint32_t tail_s = p->pw + p->Wi;
            const uint32_t tail_e = (tail_s + 128u + 63u) & ~63u;
            for (uint32_t z = tail_s & ~63u; z < tail_e; z += 64u) {
                if (z >= tail_s) {
                    *(HVX_Vector *)(lbuf + z) = vzero;
                } else {
                    for (uint32_t i = tail_s; i < z + 64u; ++i) lbuf[i] = (__fp16)0.0f;
                }
            }
        }
        for (uint32_t ow = 0u; ow < p->Wo; ow += 64u) {
            const uint32_t n = (p->Wo - ow < 64u) ? (p->Wo - ow) : 64u;
            HVX_Vector alo = b_lo, ahi = b_hi;
            if (use_lbuf) {
                const HVX_Vector x0 = *(const HVX_UVector *)(lbuf + ow);
                const HVX_Vector x1 = *(const HVX_UVector *)(lbuf + ow + 64u);
                for (uint32_t kw = 0u; kw < p->KW; ++kw) {
                    uint16_t wu;
                    __builtin_memcpy(&wu, &wrow[kw], 2u);
                    if (wu == 0u) continue;
                    const HVX_Vector vw = Q6_V_vsplat_R(((uint32_t)wu << 16) | wu);
                    const HVX_Vector vx = (kw == 0u) ? x0 : ((kw == 64u) ? x1 : Q6_V_valign_VVR(x1, x0, kw * 2u));
                    const HVX_VectorPair pr = Q6_Wqf32_vmpy_VhfVhf(vx, vw);
                    alo = Q6_Vqf32_vadd_Vqf32Vqf32(alo, Q6_V_lo_W(pr));
                    ahi = Q6_Vqf32_vadd_Vqf32Vqf32(ahi, Q6_V_hi_W(pr));
                }
            } else {
                for (uint32_t kw = 0u; kw < p->KW; ++kw) {
                    uint16_t wu;
                    __builtin_memcpy(&wu, &wrow[kw], 2u);
                    if (wu == 0u) continue;
                    const HVX_Vector vw = Q6_V_vsplat_R(((uint32_t)wu << 16) | wu);
                    const int32_t iw0 = (int32_t)ow + (int32_t)kw - (int32_t)p->pw;
                    HVX_Vector vx;
                    if (iw0 >= 0 && (uint32_t)iw0 + n <= p->Wi) {
                        vx = (n == 64u) ? *(const HVX_UVector *)(xrow + iw0)
                                        : x1e_hvx_load_part_f16(xrow + iw0, n);
                    } else {
                        __fp16 tmp[64] __attribute__((aligned(128)));
                        for (uint32_t i = 0u; i < n; ++i) {
                            const int32_t iw = iw0 + (int32_t)i;
                            tmp[i] = (iw >= 0 && (uint32_t)iw < p->Wi) ? xrow[iw] : (__fp16)0.0f;
                        }
                        vx = *(const HVX_Vector *)tmp;
                    }
                    const HVX_VectorPair pr = Q6_Wqf32_vmpy_VhfVhf(vx, vw);
                    alo = Q6_Vqf32_vadd_Vqf32Vqf32(alo, Q6_V_lo_W(pr));
                    ahi = Q6_Vqf32_vadd_Vqf32Vqf32(ahi, Q6_V_hi_W(pr));
                }
            }
            HVX_Vector res = qf32_even_odd_to_f16(alo, ahi);
            if (p->act != X1E_NPU_ACT_NONE) res = hmx_vec_add_bias_act_f16_n(res, vzero, 0u, p->act, n);
            if (n == 64u) hvx_storeu_f16_unaligned(orow + ow, res);
            else x1e_hvx_store_part_f16(orow + ow, res, n);
        }
    }
}

static inline int x1e_exec_graph(uint8_t *vtcm_base, uint32_t vtcm_size, x1e_pool_run_fn_t pool_run_fn,
                                 const uint8_t *plan_bytes, uint32_t plan_len,
                                 dsp_remote_arg_t *pra, uint32_t total_buf_args) {
    if (!plan_bytes || plan_len < sizeof(x1e_npu_graph_hdr_t)) return -1;
    const x1e_npu_graph_hdr_t *hdr = (const x1e_npu_graph_hdr_t *)plan_bytes;
    if (hdr->magic != X1E_NPU_GRAPH_MAGIC || hdr->n_tensors > 1024u || hdr->n_ops > 1024u) return -2;
    const size_t need_plan = sizeof(x1e_npu_graph_hdr_t)
                           + (size_t)hdr->n_tensors * sizeof(x1e_npu_graph_tensor_t)
                           + (size_t)hdr->n_ops * sizeof(x1e_npu_graph_op_t);
    if (plan_len < need_plan) return -3;
    if (!vtcm_base || vtcm_size <= X1E_VTCM_ARENA_BASE_OFF) return -4;

    const uint32_t arena_aligned = (hdr->arena_bytes + 4095u) & ~4095u;
    if (vtcm_size <= X1E_VTCM_SCRATCH_BASE_OFF + arena_aligned + 256u * 1024u) return -5;
    const uint32_t scratch_cap = vtcm_size - X1E_VTCM_SCRATCH_BASE_OFF - arena_aligned;
    uint8_t *arena_base = vtcm_base + vtcm_size - arena_aligned;
    const uint32_t arena_cap = arena_aligned;

    const x1e_npu_graph_tensor_t *ts = (const x1e_npu_graph_tensor_t *)(plan_bytes + sizeof(x1e_npu_graph_hdr_t));
    const x1e_npu_graph_op_t *ops = (const x1e_npu_graph_op_t *)(ts + hdr->n_tensors);

    x1e_gtensor_resolved_t *rt = g_exec_rt;
    for (uint32_t i = 0u; i < hdr->n_tensors; ++i) {
        rt[i].loc = ts[i].loc;
        rt[i].dtype = ts[i].dtype;
        rt[i].byte_size = ts[i].byte_size;
        for (int d = 0; d < 4; ++d) rt[i].dims[d] = ts[i].dims[d];
        if (ts[i].loc == X1E_NPU_TLOC_VTCM_ARENA) {
            if ((uint64_t)ts[i].byte_offset + ts[i].byte_size > arena_cap) return -6;
            rt[i].ptr = arena_base + ts[i].byte_offset;
        } else {
            if (ts[i].ext_idx == 0u || ts[i].ext_idx >= total_buf_args) return -7;
            if ((uint64_t)ts[i].byte_offset + ts[i].byte_size > pra[ts[i].ext_idx].buf.nLen) return -8;
            rt[i].ptr = (uint8_t *)pra[ts[i].ext_idx].buf.pv + ts[i].byte_offset;
        }
    }

    uint8_t *is_written = g_exec_written;
    __builtin_memset(is_written, 0, hdr->n_tensors);

    /* Optional per-op profiling: hdr->flags bit0 + hdr->reserved[0] = 8B-aligned offset of u64[n_ops+1] in plan */
    uint64_t *prof = NULL;
    if ((hdr->flags & X1E_NPU_GRAPH_FLAG_PROFILE) && hdr->reserved[0] && (hdr->reserved[0] & 7u) == 0u &&
        (uint64_t)hdr->reserved[0] + 8ull * (hdr->n_ops + 1u) <= plan_len) {
        prof = (uint64_t *)(uintptr_t)(plan_bytes + hdr->reserved[0]);
    }

    g_x1e_phase_on = 0u;
    if (prof && (uint64_t)hdr->reserved[0] + 8ull * (hdr->n_ops + 9u) <= plan_len) {
        g_x1e_phase_on = 1u;
        for (int k = 0; k < 8; ++k) g_x1e_phase[k] = 0u;
    }

    const int graph_hmx_mlrc = x1e_hmx_hw_lock_scoped();
    g_x1e_hmx_held = (graph_hmx_mlrc == 0) ? 1u : 0u;
    int exec_rc = 0;

    for (uint32_t oi = 0u; oi < hdr->n_ops; ++oi) {
        const x1e_npu_graph_op_t *op = &ops[oi];
        if (prof) prof[oi] = read_pcycles();
        if (op->out >= hdr->n_tensors) { exec_rc = -9; goto out_unlock; }
        is_written[op->out] = 1u;
        const x1e_gtensor_resolved_t *to = &rt[op->out];

        switch (op->opcode) {
        case X1E_NPU_GOP_GEMM_F16: {
            if (op->n_inputs < 2u || op->in[0] >= hdr->n_tensors || op->in[1] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            const x1e_gtensor_resolved_t *ta = &rt[op->in[0]];
            const x1e_gtensor_resolved_t *tb = &rt[op->in[1]];
            const __fp16 *bias = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? (const __fp16 *)rt[op->in[2]].ptr : NULL;
            const uint32_t M = op->p[0], N = op->p[1], K = op->p[2];
            uint32_t gflags = (uint32_t)op->flags | X1E_NPU_FLAG_WITH_ACT(op->act);
            if (tb->dtype == X1E_NPU_DTYPE_HMX_F16_PREPACK) gflags |= X1E_NPU_GEMM_FLAG_B_PREPACKED;
            int rc = x1e_hmx_gemm_f16(vtcm_base, scratch_cap, pool_run_fn, M, N, K, gflags,
                                      (const __fp16 *)ta->ptr, (const __fp16 *)tb->ptr, bias, op->p[3], (__fp16 *)to->ptr);
            if (rc != 0) { exec_rc = rc; goto out_unlock; }
            break;
        }

        case X1E_NPU_GOP_GEMM_W8A8: {
            if (op->n_inputs < 2u || op->in[0] >= hdr->n_tensors || op->in[1] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            const __fp16 *bias = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? (const __fp16 *)rt[op->in[2]].ptr : NULL;
            const float *ws = (op->n_inputs >= 4u && op->in[3] < hdr->n_tensors) ? (const float *)rt[op->in[3]].ptr : NULL;
            int rc = x1e_hmx_gemm_w8a8(vtcm_base, scratch_cap, op->p[0], op->p[1], op->p[2],
                                       (uint32_t)op->flags | X1E_NPU_FLAG_WITH_ACT(op->act),
                                       rt[op->in[0]].ptr, (const int8_t *)rt[op->in[1]].ptr, ws, bias, (__fp16 *)to->ptr);
            if (rc != 0) { exec_rc = rc; goto out_unlock; }
            break;
        }

        case X1E_NPU_GOP_CONV2D_F16: {
            if (op->n_inputs < 2u || op->in[0] >= hdr->n_tensors || op->in[1] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const x1e_gtensor_resolved_t *tw = &rt[op->in[1]];
            const __fp16 *bias = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? (const __fp16 *)rt[op->in[2]].ptr : NULL;
            const uint32_t Nb = op->p[0], Ci = op->p[1], Hi = op->p[2], Wi = op->p[3];
            const uint32_t Co = op->p[4], KH = op->p[5], KW = op->p[6];
            const uint32_t sh = op->p[7] ? op->p[7] : 1u, sw = op->p[8] ? op->p[8] : 1u;
            const uint32_t ph = op->p[9], pw = op->p[10], groups = op->p[11] ? op->p[11] : 1u;
            const uint32_t Ho = (Hi + 2u * ph - KH) / sh + 1u;
            const uint32_t Wo = (Wi + 2u * pw - KW) / sw + 1u;
            const uint32_t cflags = (uint32_t)op->flags | X1E_NPU_FLAG_WITH_ACT(op->act)
                                  | ((tw->dtype == X1E_NPU_DTYPE_HMX_F16_PREPACK) ? X1E_NPU_GEMM_FLAG_B_PREPACKED : 0u);
            if (groups == Ci && Ci == Co && KH == 3u && KW == 3u && sh == sw && ph == pw) {
                dwconv3_v2_ctx_t dctx = { Co, Hi, Wi, sh, ph, op->act, Ho, Wo, (op->flags & X1E_NPU_FLAG_NHWC) ? 1u : 0u, Nb,
                                          (const __fp16 *)ti->ptr, (const __fp16 *)tw->ptr, bias, (__fp16 *)to->ptr };
                pool_run_fn(4u, dwconv3_v2_worker, &dctx);
            } else if (groups == Ci && Ci == Co && KH == 1u && Hi == 1u && Ho == 1u && sw == 1u &&
                       !(cflags & (X1E_NPU_FLAG_NHWC | X1E_NPU_GEMM_FLAG_B_PREPACKED))) {
                const uint32_t kw_stride = (cflags & X1E_NPU_CONV_FLAG_KW_PADDED) ? (KW + (KW & 1u)) : KW;
                x1e_dwconv1d_ctx_t d1ctx = {
                    (const __fp16 *)ti->ptr, (const __fp16 *)tw->ptr, bias, (__fp16 *)to->ptr,
                    Nb, Ci, Wi, Wo, KW, kw_stride, pw, op->act
                };
                pool_run_fn((Nb * Ci >= 4u) ? 4u : 1u, x1e_dwconv1d_worker, &d1ctx);
            } else if (groups == 1u) {
                int rc = x1e_hmx_conv2d_f16(vtcm_base, scratch_cap, pool_run_fn,
                                            Nb, Ci, Hi, Wi, Co, KH, KW, sh, sw, ph, pw, 1u, 1u,
                                            Ho, Wo, cflags, (const __fp16 *)ti->ptr, (const __fp16 *)tw->ptr, bias, (__fp16 *)to->ptr);
                if (rc != 0) { exec_rc = rc; goto out_unlock; }
            } else {
                if (!(cflags & (X1E_NPU_FLAG_NHWC | X1E_NPU_GEMM_FLAG_B_PREPACKED)) &&
                    x1e_hmx_conv2d_nchw_t(vtcm_base, scratch_cap, pool_run_fn, Nb, Ci, Hi, Wi, Co, KH, KW, sh, sw,
                                          ph, pw, 1u, 1u, Ho, Wo, op->act, groups,
                                          (cflags & X1E_NPU_CONV_FLAG_KW_PADDED) ? 1u : 0u, (const __fp16 *)ti->ptr,
                                          (const __fp16 *)tw->ptr, bias, (__fp16 *)to->ptr) == 0) break;
                if (cflags & X1E_NPU_CONV_FLAG_KW_PADDED) { exec_rc = -101; goto out_unlock; }
                /* Group convolution (each group g handles Ci/groups -> Co/groups in NCHW) */
                const uint32_t ci_g = Ci / groups, co_g = Co / groups;
                for (uint32_t nb = 0u; nb < Nb; ++nb) {
                    for (uint32_t g = 0u; g < groups; ++g) {
                        int rc = x1e_hmx_conv2d_f16(vtcm_base, scratch_cap, pool_run_fn,
                                                    1u, ci_g, Hi, Wi, co_g, KH, KW, sh, sw, ph, pw, 1u, 1u,
                                                    Ho, Wo, cflags,
                                                    (const __fp16 *)ti->ptr + ((size_t)nb * Ci + (size_t)g * ci_g) * Hi * Wi,
                                                    (const __fp16 *)tw->ptr + (size_t)g * co_g * ci_g * KH * KW,
                                                    bias ? (bias + (size_t)g * co_g) : NULL,
                                                    (__fp16 *)to->ptr + ((size_t)nb * Co + (size_t)g * co_g) * Ho * Wo);
                        if (rc != 0) { exec_rc = rc; goto out_unlock; }
                    }
                }
            }
            break;
        }

        case X1E_NPU_GOP_DWCONV3_F16: {
            if (op->n_inputs < 2u) { exec_rc = -10; goto out_unlock; }
            const __fp16 *bias = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? (const __fp16 *)rt[op->in[2]].ptr : NULL;
            dwconv3_v2_ctx_t dctx = {
                op->p[0], op->p[1], op->p[2], op->p[3] ? op->p[3] : 1u, op->p[4], op->act,
                op->p[5], op->p[6], (op->flags & X1E_NPU_FLAG_NHWC) ? 1u : 0u, op->p[7] ? op->p[7] : 1u,
                (const __fp16 *)rt[op->in[0]].ptr, (const __fp16 *)rt[op->in[1]].ptr, bias, (__fp16 *)to->ptr
            };
            pool_run_fn(4u, dwconv3_v2_worker, &dctx);
            break;
        }

        case X1E_NPU_GOP_BINARY_EW: {
            if (op->n_inputs < 2u) { exec_rc = -10; goto out_unlock; }
            const x1e_gtensor_resolved_t *ta = &rt[op->in[0]];
            const x1e_gtensor_resolved_t *tb = &rt[op->in[1]];
            const uint32_t bin_op = op->p[0];
            const uint32_t elms_o = x1e_gtensor_elms(to);
            const uint32_t elms_b = x1e_gtensor_elms(tb);
            const uint32_t bcast_mode = op->p[1]; /* 0=same/elemwise, 1=scalar_b, 2=channel(NCHW C=p[2],HW=p[3]), 3=lastdim(M*N,N=p[2]) */
            const uint32_t ew_C = op->p[2] ? op->p[2] : 1u, ew_HW = op->p[3] ? op->p[3] : 1u;
            if (ta->dtype == X1E_NPU_DTYPE_FP16 && tb->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16 &&
                x1e_gtensor_elms(ta) == elms_o && bin_op <= X1E_NPU_BIN_MAX &&
                ((bcast_mode == 0u && elms_b == elms_o) || (bcast_mode == 1u && elms_b >= 1u) ||
                 (bcast_mode == 2u && elms_b >= ew_C && (elms_o % ew_HW) == 0u) ||
                 (bcast_mode == 3u && elms_b >= ew_C && (elms_o % ew_C) == 0u))) {
                x1e_ew_ctx_t ec = { (const __fp16 *)ta->ptr, (const __fp16 *)tb->ptr, (__fp16 *)to->ptr,
                                    0u, 0u, elms_o, 0u, 1u, bin_op, op->act };
                if (bcast_mode == 2u)      { ec.run = ew_HW; ec.b_mode = 1u; ec.bC = ew_C; }
                else if (bcast_mode == 3u) { ec.run = ew_C;  ec.b_mode = 2u; }
                else                       { ec.run = 4096u; ec.b_mode = (bcast_mode == 1u) ? 1u : 0u; }
                ec.rows = (elms_o + ec.run - 1u) / ec.run;
                pool_run_fn((elms_o >= 8192u) ? 4u : 1u, x1e_ew_worker, &ec);
            } else if (bcast_mode == 4u && ta->dtype == X1E_NPU_DTYPE_FP16 &&
                       tb->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16 &&
                       bin_op <= X1E_NPU_BIN_MAX) {
                uint32_t od[4], sa[4], sb[4];
                for (int k = 0; k < 4; ++k) od[k] = to->dims[k] ? to->dims[k] : 1u;
                x1e_bcast_st4(ta->dims, od, sa);
                x1e_bcast_st4(tb->dims, od, sb);
                if (sa[3] <= 1u && sb[3] <= 1u) {
                    x1e_ew_bcast4_ctx_t bc = {
                        (const __fp16 *)ta->ptr, (const __fp16 *)tb->ptr, (__fp16 *)to->ptr,
                        {od[0], od[1], od[2], od[3]}, {sa[0], sa[1], sa[2], sa[3]},
                        {sb[0], sb[1], sb[2], sb[3]}, bin_op, op->act
                    };
                    const uint32_t rows = od[0] * od[1] * od[2];
                    pool_run_fn((elms_o >= 4096u && rows >= 4u) ? 4u : 1u, x1e_ew_bcast4_worker, &bc);
                } else {
                    goto bin_ew_bcast4_scalar;
                }
            } else if (bcast_mode == 4u) {
bin_ew_bcast4_scalar: ;
                uint32_t od[4], sa[4], sb[4];
                for (int k = 0; k < 4; ++k) od[k] = to->dims[k] ? to->dims[k] : 1u;
                x1e_bcast_st4(ta->dims, od, sa);
                x1e_bcast_st4(tb->dims, od, sb);
                uint32_t oi = 0u;
                for (uint32_t o0 = 0u; o0 < od[0]; ++o0)
                    for (uint32_t o1 = 0u; o1 < od[1]; ++o1)
                        for (uint32_t o2 = 0u; o2 < od[2]; ++o2)
                            for (uint32_t o3 = 0u; o3 < od[3]; ++o3) {
                                uint32_t ia = o0 * sa[0] + o1 * sa[1] + o2 * sa[2] + o3 * sa[3];
                                uint32_t ib = o0 * sb[0] + o1 * sb[1] + o2 * sb[2] + o3 * sb[3];
                                float a = x1e_read_val(ta, ia), b = x1e_read_val(tb, ib), r = 0.0f;
                                switch (bin_op) {
                                case X1E_NPU_BIN_ADD: r = a + b; break;
                                case X1E_NPU_BIN_SUB: r = a - b; break;
                                case X1E_NPU_BIN_MUL: r = a * b; break;
                                case X1E_NPU_BIN_DIV: r = (b != 0.0f) ? (a / b) : 0.0f; break;
                                case X1E_NPU_BIN_MIN: r = (a < b) ? a : b; break;
                                case X1E_NPU_BIN_MAX: r = (a > b) ? a : b; break;
                                }
                                x1e_write_val(to, oi++, x1e_apply_act(r, op->act));
                            }
            } else {
                const uint32_t C = op->p[2] ? op->p[2] : 1u, HW = op->p[3] ? op->p[3] : 1u;
                for (uint32_t i = 0u; i < elms_o; ++i) {
                    uint32_t bi = i;
                    if (bcast_mode == 1u) bi = 0u;
                    else if (bcast_mode == 2u) bi = (i / HW) % C;
                    else if (bcast_mode == 3u) bi = i % C;
                    else if (elms_b > 0u) bi = i % elms_b;
                    float a = x1e_read_val(ta, i), b = x1e_read_val(tb, bi), r = 0.0f;
                    switch (bin_op) {
                    case X1E_NPU_BIN_ADD: r = a + b; break;
                    case X1E_NPU_BIN_SUB: r = a - b; break;
                    case X1E_NPU_BIN_MUL: r = a * b; break;
                    case X1E_NPU_BIN_DIV: r = (b != 0.0f) ? (a / b) : 0.0f; break;
                    case X1E_NPU_BIN_MIN: r = (a < b) ? a : b; break;
                    case X1E_NPU_BIN_MAX: r = (a > b) ? a : b; break;
                    }
                    x1e_write_val(to, i, x1e_apply_act(r, op->act));
                }
            }
            break;
        }

        case X1E_NPU_GOP_UNARY_ACT: {
            const x1e_gtensor_resolved_t *ta = &rt[op->in[0]];
            const uint32_t elms = x1e_gtensor_elms(to);
            const uint32_t uact = op->act ? op->act : op->p[0];
            if (ta->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16 &&
                x1e_gtensor_elms(ta) == elms && uact <= X1E_NPU_ACT_EXP) {
                x1e_unary_ctx_t uc = { (const __fp16 *)ta->ptr, (__fp16 *)to->ptr, elms, uact };
                pool_run_fn((elms >= 4096u) ? 4u : 1u, x1e_unary_worker, &uc);
                break;
            }
            for (uint32_t i = 0u; i < elms; ++i) x1e_write_val(to, i, x1e_apply_act(x1e_read_val(ta, i), uact));
            break;
        }

        case X1E_NPU_GOP_NORM: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t norm_kind = op->p[0];
            float eps = 1e-5f;
            __builtin_memcpy(&eps, &op->p[1], 4u);
            if (eps <= 0.0f) eps = 1e-5f;
            if (norm_kind == X1E_NPU_NORM_BATCH) {
                /* Pre-baked gamma*x + beta per channel */
                const x1e_gtensor_resolved_t *tg = &rt[op->in[1]];
                const x1e_gtensor_resolved_t *tb = (op->n_inputs >= 3u) ? &rt[op->in[2]] : NULL;
                const uint32_t Nb = op->p[2] ? op->p[2] : 1u, C = op->p[3] ? op->p[3] : 1u, HW = op->p[4] ? op->p[4] : 1u;
                const uint32_t nhwc = (op->flags & X1E_NPU_FLAG_NHWC) ? 1u : 0u;
                for (uint32_t n = 0u; n < Nb; ++n) {
                    if (!nhwc) {
                        for (uint32_t c = 0u; c < C; ++c) {
                            float g = x1e_read_val(tg, c), b = tb ? x1e_read_val(tb, c) : 0.0f;
                            size_t off = ((size_t)n * C + c) * HW;
                            for (uint32_t k = 0u; k < HW; ++k)
                                x1e_write_val(to, off + k, x1e_apply_act(x1e_read_val(ti, off + k) * g + b, op->act));
                        }
                    } else {
                        for (uint32_t k = 0u; k < HW; ++k) {
                            size_t off = ((size_t)n * HW + k) * C;
                            for (uint32_t c = 0u; c < C; ++c) {
                                float g = x1e_read_val(tg, c), b = tb ? x1e_read_val(tb, c) : 0.0f;
                                x1e_write_val(to, off + c, x1e_apply_act(x1e_read_val(ti, off + c) * g + b, op->act));
                            }
                        }
                    }
                }
            } else {
                /* LayerNorm / RMSNorm along last axis D = p[2] across R rows */
                const x1e_gtensor_resolved_t *tg = (op->n_inputs >= 2u && op->in[1] < hdr->n_tensors) ? &rt[op->in[1]] : NULL;
                const x1e_gtensor_resolved_t *tb = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? &rt[op->in[2]] : NULL;
                const uint32_t D = op->p[2] ? op->p[2] : to->dims[3];
                const uint32_t R = x1e_gtensor_elms(ti) / D;
                if (ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16 &&
                    (!tg || tg->dtype == X1E_NPU_DTYPE_FP16) && (!tb || tb->dtype == X1E_NPU_DTYPE_FP16)) {
                    x1e_layernorm_ctx_t lc = {
                        (const __fp16 *)ti->ptr, tg, tb, (__fp16 *)to->ptr,
                        R, D, (norm_kind == X1E_NPU_NORM_LAYER) ? 1u : 0u, op->act, eps,
                        tg ? x1e_gtensor_elms(tg) : 0u, tb ? x1e_gtensor_elms(tb) : 0u
                    };
                    pool_run_fn((R >= 4u) ? 4u : 1u, x1e_layernorm_worker, &lc);
                    break;
                }
                for (uint32_t r = 0u; r < R; ++r) {
                    const uint32_t base = r * D;
                    float mean = 0.0f;
                    if (norm_kind == X1E_NPU_NORM_LAYER) {
                        for (uint32_t d = 0u; d < D; ++d) mean += x1e_read_val(ti, base + d);
                        mean /= (float)D;
                    }
                    float var = 0.0f;
                    for (uint32_t d = 0u; d < D; ++d) {
                        float diff = x1e_read_val(ti, base + d) - mean;
                        var += diff * diff;
                    }
                    float inv_std = 1.0f / x1e_fast_sqrtf(var / (float)D + eps);
                    for (uint32_t d = 0u; d < D; ++d) {
                        float v = (x1e_read_val(ti, base + d) - mean) * inv_std;
                        if (tg) v *= x1e_read_val(tg, d);
                        if (tb) v += x1e_read_val(tb, d);
                        x1e_write_val(to, base + d, x1e_apply_act(v, op->act));
                    }
                }
            }
            break;
        }

        case X1E_NPU_GOP_SOFTMAX: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t D = op->p[0] ? op->p[0] : x1e_gtensor_elms(ti);
            const uint32_t inner = op->p[2] ? op->p[2] : 1u;
            if (inner > 1u && ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16) {
                const uint32_t outer = op->p[1] ? op->p[1] : (x1e_gtensor_elms(ti) / (D * inner));
                x1e_softmax_ctx_t sc = { ti, to, D, outer, inner };
                const uint32_t blks = outer * ((inner + 63u) >> 6);
                pool_run_fn((blks >= 4u) ? 4u : 1u, x1e_softmax_axis_worker, &sc);
                break;
            }
            const uint32_t R = x1e_gtensor_elms(ti) / D;
            x1e_softmax_ctx_t sc = { ti, to, D, R, 1u };
            pool_run_fn((R >= 64u) ? 4u : 1u, x1e_softmax_worker, &sc);
            break;
        }

        case X1E_NPU_GOP_POOL: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t ptype = op->p[0], Nb = op->p[1] ? op->p[1] : 1u, C = op->p[2];
            const uint32_t Hi = op->p[3], Wi = op->p[4], KH = op->p[5], KW = op->p[6];
            const uint32_t sh = op->p[7] ? op->p[7] : 1u, sw = op->p[8] ? op->p[8] : 1u;
            const uint32_t ph = op->p[9], pw = op->p[10];
            const uint32_t Ho = (ptype == X1E_NPU_POOL_GLOBAL_AVG) ? 1u : ((Hi + 2u * ph - KH) / sh + 1u);
            const uint32_t Wo = (ptype == X1E_NPU_POOL_GLOBAL_AVG) ? 1u : ((Wi + 2u * pw - KW) / sw + 1u);
            const uint32_t nhwc = (op->flags & X1E_NPU_FLAG_NHWC) ? 1u : 0u;
            const uint32_t kH = (ptype == X1E_NPU_POOL_GLOBAL_AVG) ? Hi : KH;
            const uint32_t kW = (ptype == X1E_NPU_POOL_GLOBAL_AVG) ? Wi : KW;
            if (!nhwc && ptype != X1E_NPU_POOL_GLOBAL_AVG && KH == 2u && KW == 2u && sh == 2u && sw == 2u &&
                ph == 0u && pw == 0u && Ho * 2u <= Hi && Wo * 2u <= Wi &&
                ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16) {
                x1e_pool22_ctx_t pc = { (const __fp16 *)ti->ptr, (__fp16 *)to->ptr, Nb * C, Hi, Wi, Ho, Wo,
                                        (ptype == X1E_NPU_POOL_MAX) ? 1u : 0u, op->act };
                pool_run_fn((Nb * C * Ho >= 16u) ? 4u : 1u, x1e_pool22_worker, &pc);
                break;
            }
            if (!nhwc && ptype != X1E_NPU_POOL_GLOBAL_AVG && KH == 2u && sh == 2u && ph == 0u && sw == 1u &&
                (KW == 1u || KW == 2u) && pw <= 1u && !(KW == 1u && pw != 0u) &&
                Ho * 2u <= Hi && ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16) {
                x1e_pool2_sw1_ctx_t pc1 = { (const __fp16 *)ti->ptr, (__fp16 *)to->ptr, Nb * C, Hi, Wi, Ho, Wo,
                                            KW, pw, (ptype == X1E_NPU_POOL_MAX) ? 1u : 0u, op->act };
                pool_run_fn((Nb * C * Ho >= 16u) ? 4u : 1u, x1e_pool2_sw1_worker, &pc1);
                break;
            }
            if (!nhwc && ptype == X1E_NPU_POOL_GLOBAL_AVG && op->act == X1E_NPU_ACT_NONE &&
                ti->dtype == X1E_NPU_DTYPE_FP16 && Hi * Wi >= 64u) {
                x1e_rsum_ctx_t rc = { (const __fp16 *)ti->ptr, to, Nb * C, Hi * Wi, 1u };
                pool_run_fn((Nb * C >= 4u) ? 4u : 1u, x1e_rsum_worker, &rc);
                break;
            }
            for (uint32_t n = 0u; n < Nb; ++n) {
                for (uint32_t c = 0u; c < C; ++c) {
                    for (uint32_t oh = 0u; oh < Ho; ++oh) {
                        for (uint32_t ow = 0u; ow < Wo; ++ow) {
                            float acc = (ptype == X1E_NPU_POOL_MAX) ? -65504.0f : 0.0f;
                            uint32_t cnt = 0u;
                            for (uint32_t kh = 0u; kh < kH; ++kh) {
                                int32_t ih = (int32_t)(oh * sh + kh) - (int32_t)((ptype == X1E_NPU_POOL_GLOBAL_AVG) ? 0u : ph);
                                if (ih < 0 || (uint32_t)ih >= Hi) continue;
                                for (uint32_t kw = 0u; kw < kW; ++kw) {
                                    int32_t iw = (int32_t)(ow * sw + kw) - (int32_t)((ptype == X1E_NPU_POOL_GLOBAL_AVG) ? 0u : pw);
                                    if (iw < 0 || (uint32_t)iw >= Wi) continue;
                                    uint32_t idx = nhwc ? (((n * Hi + (uint32_t)ih) * Wi + (uint32_t)iw) * C + c)
                                                        : (((n * C + c) * Hi + (uint32_t)ih) * Wi + (uint32_t)iw);
                                    float v = x1e_read_val(ti, idx);
                                    if (ptype == X1E_NPU_POOL_MAX) { if (v > acc) acc = v; }
                                    else { acc += v; }
                                    cnt++;
                                }
                            }
                            if (ptype != X1E_NPU_POOL_MAX && cnt > 0u) acc /= (float)cnt;
                            uint32_t oidx = nhwc ? (((n * Ho + oh) * Wo + ow) * C + c)
                                                 : (((n * C + c) * Ho + oh) * Wo + ow);
                            x1e_write_val(to, oidx, x1e_apply_act(acc, op->act));
                        }
                    }
                }
            }
            break;
        }

        case X1E_NPU_GOP_RESIZE: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t mode = op->p[0], Nb = op->p[1] ? op->p[1] : 1u, C = op->p[2];
            const uint32_t Hi = op->p[3], Wi = op->p[4], Ho = op->p[5], Wo = op->p[6];
            const uint32_t nhwc = (op->flags & X1E_NPU_FLAG_NHWC) ? 1u : 0u;
            const uint32_t align_corners = op->p[7];
            if (mode != 1u && !nhwc && !align_corners && Ho == 2u * Hi && Wo == 2u * Wi && Hi > 0u &&
                Wi > 0u && Wi <= X1E_RSZ2_MAXW && ti->dtype == X1E_NPU_DTYPE_FP16 && to->dtype == X1E_NPU_DTYPE_FP16) {
                x1e_rsz2_ctx_t rc2 = { (const __fp16 *)ti->ptr, (__fp16 *)to->ptr, Nb * C, Hi, Wi };
                pool_run_fn(4u, x1e_rsz2_worker, &rc2);
                break;
            }
            for (uint32_t oh = 0u; oh < Ho; ++oh) {
                float fy = align_corners && Ho > 1u ? ((float)oh * (float)(Hi - 1u) / (float)(Ho - 1u))
                         : (mode == 1u)             ? ((float)oh * (float)Hi / (float)Ho)
                                                    : (((float)oh + 0.5f) * (float)Hi / (float)Ho - 0.5f);
                if (mode == 1u) { /* nearest */
                    uint32_t sy = (uint32_t)(fy + 0.0f);
                    if (sy >= Hi) sy = Hi - 1u;
                    for (uint32_t ow = 0u; ow < Wo; ++ow) {
                        uint32_t sx = (uint32_t)((float)ow * (float)Wi / (float)Wo);
                        if (sx >= Wi) sx = Wi - 1u;
                        for (uint32_t n = 0u; n < Nb; ++n) {
                            for (uint32_t c = 0u; c < C; ++c) {
                                uint32_t si = nhwc ? (((n * Hi + sy) * Wi + sx) * C + c) : (((n * C + c) * Hi + sy) * Wi + sx);
                                uint32_t di = nhwc ? (((n * Ho + oh) * Wo + ow) * C + c) : (((n * C + c) * Ho + oh) * Wo + ow);
                                x1e_copy_elem(to, di, ti, si);
                            }
                        }
                    }
                } else { /* bilinear */
                    if (fy < 0.0f) fy = 0.0f;
                    if (fy > (float)(Hi - 1u)) fy = (float)(Hi - 1u);
                    uint32_t y0 = (uint32_t)fy, y1 = (y0 + 1u < Hi) ? (y0 + 1u) : y0;
                    float dy = fy - (float)y0;
                    for (uint32_t ow = 0u; ow < Wo; ++ow) {
                        float fx = align_corners && Wo > 1u ? ((float)ow * (float)(Wi - 1u) / (float)(Wo - 1u))
                                                            : (((float)ow + 0.5f) * (float)Wi / (float)Wo - 0.5f);
                        if (fx < 0.0f) fx = 0.0f;
                        if (fx > (float)(Wi - 1u)) fx = (float)(Wi - 1u);
                        uint32_t x0 = (uint32_t)fx, x1 = (x0 + 1u < Wi) ? (x0 + 1u) : x0;
                        float dx = fx - (float)x0;
                        for (uint32_t n = 0u; n < Nb; ++n) {
                            for (uint32_t c = 0u; c < C; ++c) {
                                uint32_t i00 = nhwc ? (((n * Hi + y0) * Wi + x0) * C + c) : (((n * C + c) * Hi + y0) * Wi + x0);
                                uint32_t i01 = nhwc ? (((n * Hi + y0) * Wi + x1) * C + c) : (((n * C + c) * Hi + y0) * Wi + x1);
                                uint32_t i10 = nhwc ? (((n * Hi + y1) * Wi + x0) * C + c) : (((n * C + c) * Hi + y1) * Wi + x0);
                                uint32_t i11 = nhwc ? (((n * Hi + y1) * Wi + x1) * C + c) : (((n * C + c) * Hi + y1) * Wi + x1);
                                float v = (1.0f - dy) * ((1.0f - dx) * x1e_read_val(ti, i00) + dx * x1e_read_val(ti, i01))
                                        + dy * ((1.0f - dx) * x1e_read_val(ti, i10) + dx * x1e_read_val(ti, i11));
                                uint32_t di = nhwc ? (((n * Ho + oh) * Wo + ow) * C + c) : (((n * C + c) * Ho + oh) * Wo + ow);
                                x1e_write_val(to, di, v);
                            }
                        }
                    }
                }
            }
            break;
        }

        case X1E_NPU_GOP_CONCAT: {
            /* Concat along axis=op->p[0] (default channel C in NCHW: axis=1, NHWC: axis=3) */
            const uint32_t outer = op->p[1] ? op->p[1] : 1u;
            const uint32_t inner = op->p[2] ? op->p[2] : 1u;
            uint32_t c_off = 0u, tot_c = 0u;
            for (uint32_t k = 0u; k < op->n_inputs && k < 4u; ++k) {
                tot_c += x1e_gtensor_elms(&rt[op->in[k]]) / (outer * inner);
            }
            for (uint32_t k = 0u; k < op->n_inputs && k < 4u; ++k) {
                const x1e_gtensor_resolved_t *ti = &rt[op->in[k]];
                const uint32_t ck = x1e_gtensor_elms(ti) / (outer * inner);
                const uint32_t esz = (ti->dtype == X1E_NPU_DTYPE_FP16) ? 2u : (ti->dtype == X1E_NPU_DTYPE_FP32 ? 4u : 0u);
                for (uint32_t o = 0u; o < outer; ++o) {
                    const uint32_t sbase = o * ck * inner;
                    const uint32_t dbase = (o * tot_c + c_off) * inner;
                    if (esz && ti->dtype == to->dtype) {
                        hmx_copy_4t_ctx_t cc = { (uint8_t *)to->ptr + (size_t)dbase * esz,
                                                 (const uint8_t *)ti->ptr + (size_t)sbase * esz,
                                                 (size_t)ck * inner * esz };
                        if (cc.dst == cc.src) continue;
                        if (cc.bytes >= 4096u) pool_run_fn(4u, x1e_memcpy_4t_worker, &cc);
                        else __builtin_memcpy(cc.dst, cc.src, cc.bytes);
                        continue;
                    }
                    for (uint32_t x = 0u; x < ck * inner; ++x) x1e_write_val(to, dbase + x, x1e_read_val(ti, sbase + x));
                }
                c_off += ck;
            }
            break;
        }

        case X1E_NPU_GOP_RESHAPE_CPY: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t elms = x1e_gtensor_elms(to);
            if (ti->dtype == to->dtype && ti->byte_size == to->byte_size) {
                if (to->ptr == ti->ptr) break;
                if (to->byte_size >= 4096u) {
                    hmx_copy_4t_ctx_t mc = { (uint8_t *)to->ptr, (const uint8_t *)ti->ptr, to->byte_size };
                    pool_run_fn(4u, x1e_memcpy_4t_worker, &mc);
                } else {
                    __builtin_memcpy(to->ptr, ti->ptr, to->byte_size);
                }
            } else {
                for (uint32_t i = 0u; i < elms; ++i) x1e_write_val(to, i, x1e_read_val(ti, i));
            }
            break;
        }

        case X1E_NPU_GOP_TRANSPOSE: {
            const x1e_gtensor_resolved_t *ti = &rt[op->in[0]];
            const uint32_t d0 = op->p[0] ? op->p[0] : 1u, d1 = op->p[1] ? op->p[1] : 1u;
            const uint32_t d2 = op->p[2] ? op->p[2] : 1u, d3 = op->p[3] ? op->p[3] : 1u;
            const uint32_t p0 = op->p[4], p1 = op->p[5], p2 = op->p[6], p3 = op->p[7];
            const uint32_t od[4] = { d0, d1, d2, d3 };
            const uint32_t nd[4] = { od[p0], od[p1], od[p2], od[p3] };
            const uint32_t is[4] = { d1 * d2 * d3, d2 * d3, d3, 1u };
            const uint32_t os[4] = { nd[1] * nd[2] * nd[3], nd[2] * nd[3], nd[3], 1u };
            (void)is;
            x1e_transpose_ctx_t tc = { ti, to, { d0, d1, d2, d3 }, { p0, p1, p2, p3 }, { os[0], os[1], os[2], os[3] } };
            pool_run_fn((d0 * d1 * d2 * d3 >= 4096u) ? 4u : 1u, x1e_transpose_worker, &tc);
            break;
        }

        case X1E_NPU_GOP_MATMUL_BATCH: {
            const x1e_gtensor_resolved_t *ta = &rt[op->in[0]];
            const x1e_gtensor_resolved_t *tb = &rt[op->in[1]];
            const uint32_t B = op->p[0] ? op->p[0] : 1u, M = op->p[1], N = op->p[2], K = op->p[3];
            const uint32_t gflags = (uint32_t)op->flags | X1E_NPU_FLAG_WITH_ACT(op->act);
            for (uint32_t b = 0u; b < B; ++b) {
                const __fp16 *ap = (const __fp16 *)ta->ptr + (size_t)b * M * K;
                const __fp16 *bp = (const __fp16 *)tb->ptr + (size_t)b * K * N;
                __fp16 *cp = (__fp16 *)to->ptr + (size_t)b * M * N;
                int rc = x1e_hmx_gemm_f16(vtcm_base, scratch_cap, pool_run_fn, M, N, K, gflags, ap, bp, NULL, 0u, cp);
                if (rc != 0) { exec_rc = rc; goto out_unlock; }
            }
            break;
        }

        case X1E_NPU_GOP_SLICE:
            if (op->n_inputs < 1u || op->in[0] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            x1e_op_slice(op, &rt[op->in[0]], to, pool_run_fn);
            break;

        case X1E_NPU_GOP_TILE:
            if (op->n_inputs < 1u || op->in[0] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            x1e_op_tile(op, &rt[op->in[0]], to);
            break;

        case X1E_NPU_GOP_REDUCE:
            if (op->n_inputs < 1u || op->in[0] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            if ((op->p[0] == X1E_NPU_RED_SUM || op->p[0] == X1E_NPU_RED_MEAN) && (op->p[3] ? op->p[3] : 1u) == 1u &&
                rt[op->in[0]].dtype == X1E_NPU_DTYPE_FP16 && (op->p[2] ? op->p[2] : 1u) >= 64u) {
                x1e_rsum_ctx_t rc = { (const __fp16 *)rt[op->in[0]].ptr, to, op->p[1] ? op->p[1] : 1u,
                                      op->p[2], (op->p[0] == X1E_NPU_RED_MEAN) ? 1u : 0u };
                pool_run_fn((rc.outer >= 4u) ? 4u : 1u, x1e_rsum_worker, &rc);
                break;
            }
            x1e_op_reduce(op, &rt[op->in[0]], to);
            break;

        case X1E_NPU_GOP_GATHER:
            if (op->n_inputs < 2u || op->in[0] >= hdr->n_tensors || op->in[1] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            x1e_op_gather(op, &rt[op->in[0]], &rt[op->in[1]], to);
            break;

        case X1E_NPU_GOP_CMP_SELECT: {
            if (op->n_inputs < 2u || op->in[0] >= hdr->n_tensors || op->in[1] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            const x1e_gtensor_resolved_t *tc = (op->n_inputs >= 3u && op->in[2] < hdr->n_tensors) ? &rt[op->in[2]] : NULL;
            x1e_op_cmp_select(op, &rt[op->in[0]], &rt[op->in[1]], tc, to, pool_run_fn);
            break;
        }

        case X1E_NPU_GOP_PAD:
            if (op->n_inputs < 1u || op->in[0] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            x1e_op_pad(op, &rt[op->in[0]], to, pool_run_fn);
            break;

        case X1E_NPU_GOP_BGRA8_TO_NCHW_F16: {
            if (op->n_inputs < 1u || op->in[0] >= hdr->n_tensors) { exec_rc = -10; goto out_unlock; }
            const x1e_npu_graph_tensor_t *it = &ts[op->in[0]];
            uint32_t iblen = (it->loc == X1E_NPU_TLOC_EXT_BUF) ? pra[it->ext_idx].buf.nLen : rt[op->in[0]].byte_size;
            x1e_op_bgra8_to_nchw_f16(op, &rt[op->in[0]], iblen, to, pool_run_fn);
            break;
        }

        default:
            exec_rc = -20;
            goto out_unlock;
        }
    }

out_unlock:
    g_x1e_hmx_held = 0u;
    x1e_hmx_hw_unlock_scoped(graph_hmx_mlrc);
    if (exec_rc != 0) return exec_rc;

    for (uint32_t i = 0u; i < hdr->n_tensors; ++i) {
        if (rt[i].loc == X1E_NPU_TLOC_EXT_BUF && is_written[i] && (ts[i].ext_idx >= 3u || total_buf_args <= 3u)) {
            l2flush_range(rt[i].ptr, rt[i].byte_size);
        }
    }
    if (prof) {
        prof[hdr->n_ops] = read_pcycles();
        uint32_t n_stamps = hdr->n_ops + 1u;
        if (g_x1e_phase_on) {
            for (int k = 0; k < 8; ++k) prof[hdr->n_ops + 1u + (uint32_t)k] = g_x1e_phase[k];
            g_x1e_phase_on = 0u;
            n_stamps += 8u;
        }
        l2flush_range(prof, 8u * n_stamps);
    }
    return 0;
}

#endif /* X1E_NPU_GRAPH_H */
