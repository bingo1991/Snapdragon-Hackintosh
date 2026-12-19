/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EFastRpcCore.h: Pure-C, allocation-free Qualcomm FastRPC SMQ v2 + Reverse
 * Listener (adsp_listener / remotectl / apps_std) protocol engine for X1E80100
 * ADSP sensors PD (msm/adsp/sensor_pd).
 *
 * Adapted from BSD-2-Clause-Patent UniXNU-j716f/package/sensors/J716fFastRpcCore.h,
 * extended with SM8750/X1E80100 apps_std method 31 escape (stat=31, ftrunc=32,
 * frename=33), flen (10 & 12), feof (12), fgets (20), fileExists (22),
 * fremove (24 & 25), mkdir (29), and adsp_listener_get_in_bufs2 (5).
 */
#ifndef X1E_FASTRPC_CORE_H
#define X1E_FASTRPC_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define X1E_FRPC_ALIGN                128u
#define X1E_FRPC_MAX_FDLIST           16u
#define X1E_FRPC_MAX_CRCLIST          64u
#define X1E_FRPC_MAX_ARGS             8u

#define X1E_FRPC_HANDLE_REMOTECTL     0u
#define X1E_FRPC_HANDLE_INIT          1u
#define X1E_FRPC_HANDLE_LISTENER      3u

#define X1E_FRPC_RMID_INIT_ATTACH     0u
#define X1E_FRPC_RMID_INIT_RELEASE    1u

#define X1E_FRPC_PD_ROOT              0u
#define X1E_FRPC_PD_USER              1u
#define X1E_FRPC_PD_SENSORS           2u

#define X1E_FRPC_LISTENER_INIT2       3u
#define X1E_FRPC_LISTENER_NEXT2       4u
#define X1E_FRPC_LISTENER_GET_INBUFS2 5u

#define X1E_FRPC_AEE_SUCCESS          0u
#define X1E_FRPC_AEE_EFAILED          1u
#define X1E_FRPC_AEE_ENOMEMORY        2u
#define X1E_FRPC_AEE_EUNSUPPORTED     5u
#define X1E_FRPC_AEE_EBADPARM         7u
#define X1E_FRPC_AEE_ENOENT           0x00000017u

static inline uint32_t x1e_frpc_scalars(uint32_t method, uint32_t in_bufs, uint32_t out_bufs) {
    return ((method & 0x1Fu) << 24) | ((in_bufs & 0xFFu) << 16) | ((out_bufs & 0xFFu) << 8);
}

static inline uint32_t x1e_frpc_sc_method(uint32_t sc)  { return (sc >> 24) & 0x1Fu; }
static inline uint32_t x1e_frpc_sc_inbufs(uint32_t sc)  { return (sc >> 16) & 0xFFu; }
static inline uint32_t x1e_frpc_sc_outbufs(uint32_t sc) { return (sc >> 8)  & 0xFFu; }

/* GLINK wire structures (40 B request, 16 B response) */
typedef struct {
    int32_t  client_id;
    int32_t  tid;
    uint64_t ctx;
    uint32_t handle;
    uint32_t sc;
    uint64_t addr;
    uint64_t size;
} X1EFrpcMsg;

typedef struct {
    uint64_t ctx;
    int32_t  retval;
    uint32_t pad;
} X1EFrpcRsp;

typedef struct {
    void    *ptr;
    uint32_t len;
} X1EFrpcArg;

typedef struct {
    uint32_t in_count;
    uint32_t out_count;
    uint32_t total_count;
    uint32_t pkt_size;
    uint32_t aligned_size;
    uint32_t arg_off[X1E_FRPC_MAX_ARGS];
    uint32_t arg_len[X1E_FRPC_MAX_ARGS];
} X1EFrpcLayout;

int x1e_frpc_pack_invoke(uint8_t *dma_va, uint64_t dma_iova, uint32_t dma_cap,
                         int32_t client_id, int32_t tid, uint64_t ctx,
                         uint32_t handle, uint32_t sc,
                         const X1EFrpcArg *args,
                         X1EFrpcLayout *out_layout,
                         X1EFrpcMsg *out_msg);

void x1e_frpc_unpack_outputs(const uint8_t *dma_va, const X1EFrpcLayout *layout,
                             const X1EFrpcArg *args);

int x1e_frpc_parse_rsp(const uint8_t *buf, uint32_t len, X1EFrpcRsp *out);

typedef struct {
    const uint8_t *ptr;
    uint32_t len;
} X1EFrpcInBuf;

typedef struct {
    uint8_t *ptr;
    uint32_t len;
} X1EFrpcOutBuf;

int x1e_frpc_decode_inbufs(uint32_t n_inbufs, const uint8_t *wire, uint32_t wire_len,
                           X1EFrpcInBuf *out_bufs, uint32_t max_bufs);

uint32_t x1e_frpc_encode_outbufs(uint32_t n_outbufs, const X1EFrpcOutBuf *out_bufs,
                                 uint8_t *dst, uint32_t dst_cap);

typedef struct {
    uint64_t size;
    uint32_t mode;
    uint64_t ino;
} X1EFrpcStat;

typedef struct {
    void *ctx;
    int (*open_file)(void *ctx, const char *path, const char *mode);
    int (*close_file)(void *ctx, int fd);
    int (*read_file)(void *ctx, int fd, uint8_t *dst, uint32_t cap, uint32_t *out_read, int *out_eof);
    int (*write_file)(void *ctx, int fd, const uint8_t *src, uint32_t len, uint32_t *out_written);
    int (*seek_file)(void *ctx, int fd, int32_t offset, uint32_t whence);
    int (*tell_file)(void *ctx, int fd, int32_t *out_pos);
    int (*len_file)(void *ctx, int fd, uint64_t *out_len);
    int (*eof_file)(void *ctx, int fd, int *out_eof);
    int (*open_dir)(void *ctx, const char *path);
    int (*close_dir)(void *ctx, int dd);
    int (*read_dir)(void *ctx, int dd, char *out_name, uint32_t name_cap, uint32_t *out_ino, int *out_eof);
    int (*stat_path)(void *ctx, const char *path, X1EFrpcStat *out_st);
    int (*remove_path)(void *ctx, const char *path);
    int (*rename_path)(void *ctx, const char *old_path, const char *new_path);
    void (*log_call)(void *ctx, uint32_t handle, uint32_t method, uint32_t sc, const char *info, uint32_t aee_rc);
} X1EAppsStdOps;

uint32_t x1e_frpc_dispatch_reverse(const X1EAppsStdOps *ops,
                                   uint32_t handle, uint32_t sc,
                                   const uint8_t *in_wire, uint32_t in_wire_len,
                                   uint8_t *out_wire, uint32_t out_wire_cap,
                                   uint32_t *out_wire_len);

#ifdef __cplusplus
}
#endif

#endif /* X1E_FASTRPC_CORE_H */
