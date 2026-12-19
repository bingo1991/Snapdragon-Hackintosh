/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

extern "C" {
#include "X1ECdspCore.h"
#include "X1EFastRpcCore.h"
}

struct MockPtAlloc {
    std::vector<uint64_t *> pages;
    uint64_t next_pa = 0x100000000ULL;
};

static int mock_alloc_page(void *ctx, uint64_t **out_va, uint64_t *out_pa) {
    auto *m = static_cast<MockPtAlloc *>(ctx);
    uint64_t *p = static_cast<uint64_t *>(aligned_alloc(4096, 4096));
    if (!p) return -12;
    memset(p, 0, 4096);
    m->pages.push_back(p);
    *out_va = p;
    *out_pa = m->next_pa;
    m->next_pa += 4096ULL;
    return 0;
}

static void mock_clean_cache(void *, const void *, size_t) {}

static void test_iova_and_pt() {
    X1ECdspIovaAlloc alloc{};
    x1e_cdsp_iova_init(&alloc, 0x10000000u, 0x40000000u); // 1 GiB window [256MiB .. 1.25GiB)

    uint32_t a1 = x1e_cdsp_iova_alloc(&alloc, 0x4000u, 4096u);
    assert(a1 == 0x10000000u);
    uint32_t a2 = x1e_cdsp_iova_alloc(&alloc, 0x200000u, 0x200000u);
    assert(a2 == 0x10200000u);
    uint32_t a3 = x1e_cdsp_iova_alloc(&alloc, 0x1000u, 4096u);
    assert(a3 == 0x10004000u); // fits in gap!
    x1e_cdsp_iova_free(&alloc, a2);
    uint32_t a4 = x1e_cdsp_iova_alloc(&alloc, 0x400000u, 0x200000u);
    assert(a4 == 0x10200000u); // reuses freed 2M-aligned region

    MockPtAlloc m{};
    X1ECdspPt pt{};
    pt.ops.ctx = &m;
    pt.ops.alloc_pt_page = mock_alloc_page;
    pt.ops.clean_cache = mock_clean_cache;
    assert(mock_alloc_page(&m, &pt.l1_va, &pt.l1_pa) == 0);
    for (int i = 0; i < 4; ++i) {
        pt.l3_va[i] = static_cast<uint64_t **>(calloc(512, sizeof(uint64_t *)));
        pt.l3_pa[i] = static_cast<uint64_t *>(calloc(512, sizeof(uint64_t)));
    }

    // Map 4K + 2M block + 4K mixed contiguous run across 2M boundary:
    // Start at 0x101FE000 (8 KiB before 0x10200000), length = 8K + 2M + 8K, PA = 0x901FE000 (aligned at 0x90200000)
    assert(x1e_cdsp_pt_map_contig_run(&pt, 0x101FE000u, 0x901FE000ULL, 0x204000ULL) == 0);
    // Check L2[0x10000000>>21 = 128] has L3 table for 0x101FE000..0x101FFFFF
    uint32_t l2_pre = 0x101FE000u >> 21;
    assert((pt.l2_va[0][l2_pre] & 3ULL) == X1E_CDSP_PT_PTE_VALID);
    assert(pt.l3_va[0][l2_pre][510] == (0x901FE000ULL | X1E_CDSP_PT_PAGE_WB_IS));
    assert(pt.l3_va[0][l2_pre][511] == (0x901FF000ULL | X1E_CDSP_PT_PAGE_WB_IS));

    // Check L2[0x10200000>>21 = 129] is a 2 MiB Block!
    uint32_t l2_blk = 0x10200000u >> 21;
    assert((pt.l2_va[0][l2_blk] & 3ULL) == X1E_CDSP_PT_BLK_VALID);
    assert(pt.l2_va[0][l2_blk] == (0x90200000ULL | X1E_CDSP_PT_BLOCK_WB_IS));

    // Check L2[0x10400000>>21 = 130] has L3 entries [0..1]
    uint32_t l2_post = 0x10400000u >> 21;
    assert((pt.l2_va[0][l2_post] & 3ULL) == X1E_CDSP_PT_PTE_VALID);
    assert(pt.l3_va[0][l2_post][0] == (0x90400000ULL | X1E_CDSP_PT_PAGE_WB_IS));
    assert(pt.l3_va[0][l2_post][1] == (0x90401000ULL | X1E_CDSP_PT_PAGE_WB_IS));

    // Partial unmap of 2M block must fail safely
    assert(x1e_cdsp_pt_unmap_range(&pt, 0x10200000u, 0x1000u) != 0);
    // Full unmap across 4K + 2M + 4K must succeed cleanly
    assert(x1e_cdsp_pt_unmap_range(&pt, 0x101FE000u, 0x204000ULL) == 0);
    assert(pt.l2_va[0][l2_blk] == 0ULL);
    assert(pt.l3_va[0][l2_pre][510] == 0ULL);
    assert(pt.l3_va[0][l2_post][1] == 0ULL);

    for (int i = 0; i < 4; ++i) {
        free(pt.l3_va[i]);
        free(pt.l3_pa[i]);
    }
    for (uint64_t *p : m.pages) free(p);
    printf("[OK] test_iova_and_pt\n");
}

static void test_pack_invoke() {
    alignas(4096) uint8_t ctrl[65536];
    const uint64_t ctrl_iova = (1ULL << 32) | 0x10000000ULL;

    uint32_t in_scalar[2] = { 0x11223344u, 0x55667788u };
    uint32_t out_scalar[1] = { 0u };
    X1ECdspPackArg args[3] = {};
    // arg[0]: inline in
    args[0].ptr = in_scalar;
    args[0].len = sizeof(in_scalar);
    // arg[1]: zero-copy mapped DMA buffer in
    args[1].len = 1048576u;
    args[1].is_mapped = 1u;
    args[1].mapped_iova = (1ULL << 32) | 0x20000000ULL;
    args[1].mapped_page_size = 1048576u;
    args[1].offset = 4096u;
    // arg[2]: inline out
    args[2].ptr = out_scalar;
    args[2].len = sizeof(out_scalar);

    X1ECdspPackLayout layout{};
    X1ECdspMsg msg{};
    const uint32_t sc = x1e_cdsp_scalars(0u, 4u, 2u, 1u, 0u, 0u);
    assert(x1e_cdsp_pack_invoke(ctrl, ctrl_iova, sizeof(ctrl), 3, 101, 0xCAFEULL, 0x1234u, sc,
                                args, &layout, &msg) == 0);
    assert(msg.client_id == 3);
    assert(msg.handle == 0x1234u);
    assert(msg.sc == sc);
    assert(msg.addr == ctrl_iova);
    assert(layout.aligned_size == 4096u); // Big mapped arg[1] did NOT copy 1 MiB into ctrl!

    // Check rpra[1].pv = mapped_iova + offset
    uint64_t rpra1_pv = 0;
    memcpy(&rpra1_pv, ctrl + 16, 8);
    assert(rpra1_pv == ((1ULL << 32) | 0x20001000ULL));

    // Simulate DSP writing inline output
    uint32_t fake_res = 0xDEADBEEFu;
    memcpy(ctrl + layout.arg_off[2], &fake_res, 4);
    x1e_cdsp_unpack_outputs(ctrl, &layout, args);
    assert(out_scalar[0] == 0xDEADBEEFu);

    // Check INIT_CREATE_ATTR scalar = (7<<24)|(4<<16)
    const uint32_t sc_create = x1e_cdsp_scalars(0u, X1E_CDSP_RMID_INIT_CREATE_ATTR, 4u, 0u, 0u, 0u);
    assert(sc_create == 0x07040000u);
    printf("[OK] test_pack_invoke\n");
}

int main() {
    test_iova_and_pt();
    test_pack_invoke();
    printf("ALL CDSP HOST TESTS PASSED!\n");
    return 0;
}
