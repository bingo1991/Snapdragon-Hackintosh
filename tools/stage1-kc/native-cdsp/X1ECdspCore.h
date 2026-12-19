/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1ECdspCore.h: Pure-C, allocation-free FastRPC SMQ v2 multi-buffer / zero-copy
 * packet encoder & CDSP 32-bit IOVA + ARMv8 Stage-1 SMMU page-table helpers.
 */
#ifndef X1E_CDSP_CORE_H
#define X1E_CDSP_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define X1E_CDSP_ALIGN         128u
#define X1E_CDSP_MAX_FDLIST    16u
#define X1E_CDSP_MAX_CRCLIST   64u
#define X1E_CDSP_MAX_ARGS      16u

#define X1E_CDSP_HANDLE_REMOTECTL  0u
#define X1E_CDSP_HANDLE_INIT       1u
#define X1E_CDSP_HANDLE_UTILITIES  2u
#define X1E_CDSP_HANDLE_LISTENER   3u

#define X1E_CDSP_RMID_INIT_ATTACH       0u
#define X1E_CDSP_RMID_INIT_RELEASE      1u
#define X1E_CDSP_RMID_INIT_MMAP         4u
#define X1E_CDSP_RMID_INIT_MUNMAP       5u
#define X1E_CDSP_RMID_INIT_CREATE       6u
#define X1E_CDSP_RMID_INIT_CREATE_ATTR  7u
#define X1E_CDSP_RMID_INIT_MEM_MAP      10u
#define X1E_CDSP_RMID_INIT_MEM_UNMAP    11u

static inline uint32_t x1e_cdsp_scalars(uint32_t attr, uint32_t method,
                                        uint32_t in_bufs, uint32_t out_bufs,
                                        uint32_t in_handles, uint32_t out_handles) {
    return ((attr & 0x7u) << 29)
         | ((method & 0x1Fu) << 24)
         | ((in_bufs & 0xFFu) << 16)
         | ((out_bufs & 0xFFu) << 8)
         | ((in_handles & 0xFu) << 4)
         | (out_handles & 0xFu);
}

static inline uint32_t x1e_cdsp_sc_inbufs(uint32_t sc)     { return (sc >> 16) & 0xFFu; }
static inline uint32_t x1e_cdsp_sc_outbufs(uint32_t sc)    { return (sc >> 8)  & 0xFFu; }
static inline uint32_t x1e_cdsp_sc_inhandles(uint32_t sc)  { return (sc >> 4)  & 0xFu; }
static inline uint32_t x1e_cdsp_sc_outhandles(uint32_t sc) { return sc & 0xFu; }
static inline uint32_t x1e_cdsp_sc_total(uint32_t sc) {
    return x1e_cdsp_sc_inbufs(sc) + x1e_cdsp_sc_outbufs(sc)
         + x1e_cdsp_sc_inhandles(sc) + x1e_cdsp_sc_outhandles(sc);
}

typedef struct {
    int32_t  client_id;
    int32_t  tid;
    uint64_t ctx;
    uint32_t handle;
    uint32_t sc;
    uint64_t addr;
    uint64_t size;
} X1ECdspMsg;

typedef struct {
    uint64_t ctx;
    int32_t  retval;
    uint32_t pad;
} X1ECdspRsp;

/* Argument passed to x1e_cdsp_pack_invoke:
 * - If is_mapped == 0: inline copy from/to ptr (length bytes) inside ctrl DMA page.
 * - If is_mapped != 0: zero-copy DMA buffer already mapped in CDSP SMMU CB:
 *     mapped_iova = page-aligned (or exact) 32/39-bit IOVA,
 *     mapped_page_size = page-aligned mapped region size,
 *     dmabuf_fd = handle/fd tag (for dma handles), offset = offset inside buffer.
 */
typedef struct {
    void    *ptr;
    uint64_t len;
    uint64_t mapped_iova;
    uint64_t mapped_page_size;
    int32_t  dmabuf_fd;
    uint64_t offset;
    uint8_t  is_mapped;
} X1ECdspPackArg;

typedef struct {
    uint32_t in_bufs;
    uint32_t out_bufs;
    uint32_t in_handles;
    uint32_t out_handles;
    uint32_t total_count;
    uint32_t pkt_size;
    uint32_t aligned_size;
    uint32_t arg_off[X1E_CDSP_MAX_ARGS];
    uint64_t arg_len[X1E_CDSP_MAX_ARGS];
    uint8_t  is_mapped[X1E_CDSP_MAX_ARGS];
} X1ECdspPackLayout;

int x1e_cdsp_pack_invoke(uint8_t *ctrl_va, uint64_t ctrl_iova, uint32_t ctrl_cap,
                         int32_t client_id, int32_t tid, uint64_t ctx,
                         uint32_t handle, uint32_t sc,
                         const X1ECdspPackArg *args,
                         X1ECdspPackLayout *out_layout,
                         X1ECdspMsg *out_msg);

void x1e_cdsp_unpack_outputs(const uint8_t *ctrl_va, const X1ECdspPackLayout *layout,
                             const X1ECdspPackArg *args);

int x1e_cdsp_parse_rsp(const uint8_t *buf, uint32_t len, X1ECdspRsp *out);

/* ==================== CDSP 32-bit IOVA & Stage-1 Page Table ==================== */

/* Manage 32-bit IOVA allocations in [base, base + size) at 4 KiB or 2 MiB alignment */
#define X1E_CDSP_IOVA_MAX_SLOTS 256u

typedef struct {
    uint32_t start;
    uint32_t size;
    uint8_t  used;
} X1ECdspIovaSlot;

typedef struct {
    uint32_t base;
    uint32_t limit;
    X1ECdspIovaSlot slots[X1E_CDSP_IOVA_MAX_SLOTS];
} X1ECdspIovaAlloc;

void x1e_cdsp_iova_init(X1ECdspIovaAlloc *a, uint32_t base, uint32_t size);
uint32_t x1e_cdsp_iova_alloc(X1ECdspIovaAlloc *a, uint32_t size, uint32_t align);
void x1e_cdsp_iova_free(X1ECdspIovaAlloc *a, uint32_t addr);

/* Stage-1 ARMv8 4K-granule (T0SZ=28 -> 64 GiB, L1 covers 1 GiB/entry, L2 2 MiB/entry, L3 4 KiB/entry).
 * For CDSP, 32-bit IOVA sits in [0x10000000 .. 0xF0000000), i.e. 4 x 1 GiB slots (L1[0..3]).
 * Each L2 table has 512 entries (each 2 MiB). Supports L2 2 MiB Block or L3 4 KiB Page!
 */
#define X1E_CDSP_PT_PTE_VALID    0x3ULL
#define X1E_CDSP_PT_BLK_VALID    0x1ULL
#define X1E_CDSP_PT_ATTR_WB_IS   ((1ULL << 10) | (3ULL << 8) | (1ULL << 6)) /* AF=1, SH=IS(3), AP=RW_EL1/0(1), AttrIdx=0 */
#define X1E_CDSP_PT_PAGE_WB_IS   (X1E_CDSP_PT_ATTR_WB_IS | X1E_CDSP_PT_PTE_VALID) /* 0x743 */
#define X1E_CDSP_PT_BLOCK_WB_IS  (X1E_CDSP_PT_ATTR_WB_IS | X1E_CDSP_PT_BLK_VALID) /* 0x741 */

typedef struct {
    void *ctx;
    int (*alloc_pt_page)(void *ctx, uint64_t **out_va, uint64_t *out_pa);
    void (*clean_cache)(void *ctx, const void *va, size_t len);
} X1ECdspPtOps;

typedef struct {
    uint64_t *l1_va;
    uint64_t  l1_pa;
    uint64_t *l2_va[4];
    uint64_t  l2_pa[4];
    /* Dynamically allocated L3 tables for L1[0..3], 512 L2 slots per 1 GiB */
    uint64_t **l3_va[4];
    uint64_t  *l3_pa[4];
    X1ECdspPtOps ops;
} X1ECdspPt;

int x1e_cdsp_pt_map_contig_run(X1ECdspPt *pt, uint32_t iova, uint64_t pa, uint64_t run_bytes);
int x1e_cdsp_pt_unmap_range(X1ECdspPt *pt, uint32_t iova, uint64_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* X1E_CDSP_CORE_H */
