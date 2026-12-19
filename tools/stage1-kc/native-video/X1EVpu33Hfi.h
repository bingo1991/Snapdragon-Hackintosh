/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * X1EVpu33Hfi.h — Clean-room HFI Gen2 wire protocol, shared ring queues, and
 * HEVC/AVC hardware encoder message builders/parsers for Qualcomm X1E80100 VPU33.
 *
 * Pure C (no kernel headers) so every packet layout, ring wrap-around, and
 * buffer-size formula is verified under host ASan/UBSan before booting on hardware.
 */
#ifndef X1E_VPU33_HFI_H
#define X1E_VPU33_HFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Hardware addresses & fixed constants for Snapdragon X Elite (X1E80100)
 * ========================================================================= */
#define X1E_VPU33_MMIO_BASE         0x0AA00000ULL
#define X1E_VPU33_MMIO_SIZE         0x000F0000ULL
#define X1E_VPU33_VIDEO_CC_BASE     0x0AAF0000ULL
#define X1E_VPU33_VIDEO_CC_SIZE     0x00010000ULL
#define X1E_VPU33_GCC_BASE          0x00100000ULL
#define X1E_VPU33_GCC_SIZE          0x00200000ULL
#define X1E_VPU33_FW_CARVEOUT_PA    0x87700000ULL
#define X1E_VPU33_FW_CARVEOUT_SIZE  0x00700000ULL /* 7 MiB */
#define X1E_VPU33_PAS_ID            9u
#define X1E_VPU33_NUM_VPP_PIPE      4u

/* APPS SMMU Stream IDs from live Yoga Slim 7x DT */
#define X1E_VPU33_SMMU_SID_CORE     0x1940u
#define X1E_VPU33_SMMU_SID_AUX      0x1947u

/* TrustZone MP_VIDEO_VAR non-secure/non-pixel aperture (VPU3/VPU33).
 * [0x00000000, 0x25800000) is reserved/excluded by TrustZone CP/DRM; Linux
 * maps non-secure UC/DMA/pixel buffers in the L1[2] aperture [0x80000000, 0xC0000000).
 */
#define X1E_VPU33_CP_START          0x00000000u
#define X1E_VPU33_CP_SIZE           0x25800000u
#define X1E_VPU33_NONPIXEL_START    0x01000000u
#define X1E_VPU33_NONPIXEL_SIZE     0x24800000u
#define X1E_VPU33_IOVA_WIN_BASE     0x40000000u /* L1[1]+L1[2]+L1[3] low half = 2560 MiB within [0x25800000, 0xE0000000) */
#define X1E_VPU33_IOVA_WIN_END      0xE0000000u /* Hardware VPU3 dma_mask ceiling (0xE0000000..0xFFFFFFFF reserved) */
#define X1E_VPU33_UC_IOVA_BASE      0x80000000u
#define X1E_VPU33_PIXEL_IOVA_BASE   0x9E000000u /* inside L1[2] non-secure window */

/* SCM Memory Protection call for MP_VIDEO_VAR */
#define X1E_SCM_SVC_MP              0x0Cu
#define X1E_SCM_MP_VIDEO_VAR        0x08u

/* =========================================================================
 * VPU33 Wrapper / CPU_CS / AON MMIO register offsets (relative to 0x0AA00000)
 * ========================================================================= */
#define X1E_VPU_VCODEC_SS_IDLE0     0x00070u

#define X1E_VPU_CPU_CS_BASE         0xA0000u
#define X1E_VPU_CPU_A2HSOFTINTCLR   (X1E_VPU_CPU_CS_BASE + 0x01Cu)
#define X1E_VPU_CTRL_INIT           (X1E_VPU_CPU_CS_BASE + 0x048u)
#define X1E_VPU_CTRL_STATUS         (X1E_VPU_CPU_CS_BASE + 0x04Cu)
#define X1E_VPU_QTBL_INFO           (X1E_VPU_CPU_CS_BASE + 0x050u)
#define X1E_VPU_QTBL_ADDR           (X1E_VPU_CPU_CS_BASE + 0x054u)
#define X1E_VPU_SCIACMDARG3         (X1E_VPU_CPU_CS_BASE + 0x058u)
#define X1E_VPU_SFR_ADDR            (X1E_VPU_CPU_CS_BASE + 0x05Cu)
#define X1E_VPU_UC_REGION_ADDR      (X1E_VPU_CPU_CS_BASE + 0x064u)
#define X1E_VPU_UC_REGION_SIZE      (X1E_VPU_CPU_CS_BASE + 0x068u)
#define X1E_VPU_H2XSOFTINTEN        (X1E_VPU_CPU_CS_BASE + 0x148u)
#define X1E_VPU_CPU_IC_SOFTINT      (X1E_VPU_CPU_CS_BASE + 0x150u)
#define X1E_VPU_AHB_BRIDGE_RST      (X1E_VPU_CPU_CS_BASE + 0x160u)
#define X1E_VPU_X2RPMH              (X1E_VPU_CPU_CS_BASE + 0x168u)

#define X1E_VPU_WRAPPER_BASE        0xB0000u
#define X1E_VPU_INTR_STATUS         (X1E_VPU_WRAPPER_BASE + 0x00Cu)
#define X1E_VPU_INTR_MASK           (X1E_VPU_WRAPPER_BASE + 0x010u)
#define X1E_VPU_DBG_BRIDGE_LPI_CTL  (X1E_VPU_WRAPPER_BASE + 0x054u)
#define X1E_VPU_DBG_BRIDGE_LPI_ST   (X1E_VPU_WRAPPER_BASE + 0x058u)
#define X1E_VPU_CPU_NOC_LPI_CTL     (X1E_VPU_WRAPPER_BASE + 0x05Cu)
#define X1E_VPU_CPU_NOC_LPI_ST      (X1E_VPU_WRAPPER_BASE + 0x060u)
#define X1E_VPU_CORE_PWR_STATUS     (X1E_VPU_WRAPPER_BASE + 0x080u)
#define X1E_VPU_CORE_CLK_CFG        (X1E_VPU_WRAPPER_BASE + 0x088u)

#define X1E_VPU_TZ_BASE             0xC0000u
#define X1E_VPU_TZ_CPU_STATUS       (X1E_VPU_TZ_BASE + 0x010u)
#define X1E_VPU_TZ_CTL_AXI_CLK      (X1E_VPU_TZ_BASE + 0x014u)
#define X1E_VPU_TZ_QNS4PDX_RST      (X1E_VPU_TZ_BASE + 0x018u)

#define X1E_VPU_AON_BASE            0xE0000u
#define X1E_VPU_AON_NOC_LPI_CTL     (X1E_VPU_AON_BASE + 0x000u)
#define X1E_VPU_AON_NOC_LPI_ST      (X1E_VPU_AON_BASE + 0x004u)
#define X1E_VPU_AON_NOC_SW_RST      (X1E_VPU_AON_BASE + 0x018u)
#define X1E_VPU_AON_NOC_CLK_CTL     (X1E_VPU_AON_BASE + 0x020u)
#define X1E_VPU_AON_MVP_NOC_RST_REQ 0x1F000u
#define X1E_VPU_AON_MVP_NOC_RST_ACK 0x1F004u

/* Register bits */
#define X1E_VPU_CTRL_ERR_MASK       0x000000FEu
#define X1E_VPU_CTRL_PC_READY       0x00000100u
#define X1E_VPU_CTRL_IDLE_MSG       0x40000000u
#define X1E_VPU_INTR_A2H            (1u << 2)
#define X1E_VPU_INTR_A2HWD          (1u << 3)
#define X1E_VPU_SOFTINT_H2A_BIT     (1u << 0)
#define X1E_VPU_ARCH_LX             1u

/* =========================================================================
 * HFI Gen2 ring queue geometry & wire format
 * ========================================================================= */
#define X1E_HFI_MAX_PKT_BYTES       4096u
#define X1E_HFI_Q_ELEM_BYTES        1024u
#define X1E_HFI_Q_BUF_COUNT         64u
#define X1E_HFI_Q_MAX_SESSIONS      16u
#define X1E_HFI_QUEUE_BYTES_EACH    (X1E_HFI_Q_ELEM_BYTES * X1E_HFI_Q_BUF_COUNT * X1E_HFI_Q_MAX_SESSIONS) /* 1 MiB */
#define X1E_HFI_SFR_BYTES           4096u
#define X1E_HFI_Q_DFLT_HDR_TYPE     0x0101u

enum X1EHfiQueueId {
    X1E_HFI_Q_CMD = 0,
    X1E_HFI_Q_MSG = 1,
    X1E_HFI_Q_DBG = 2,
    X1E_HFI_Q_NUM = 3,
};

typedef struct X1EHfiQueueHeader {
    uint32_t status;
    uint32_t start_addr;
    uint16_t queue_type;
    uint16_t header_type;
    uint32_t q_size;        /* in 32-bit words */
    uint32_t pkt_size;      /* 0 = variable length */
    uint32_t pkt_drop_cnt;
    uint32_t rx_wm;
    uint32_t tx_wm;
    uint32_t rx_req;
    uint32_t tx_req;
    uint32_t rx_irq_status;
    uint32_t tx_irq_status;
    uint32_t read_idx;      /* in 32-bit words */
    uint32_t write_idx;     /* in 32-bit words */
} X1EHfiQueueHeader;

typedef struct X1EHfiQueueTable {
    uint32_t version;
    uint32_t size;
    uint32_t qhdr0_offset;
    uint32_t qhdr_size;
    uint32_t num_q;
    uint32_t num_active_q;
    uint64_t device_addr;
    char     name[256];
    X1EHfiQueueHeader q_hdr[X1E_HFI_Q_NUM];
} X1EHfiQueueTable;

#define X1E_HFI_TOTAL_QUEUE_BYTES \
    ((uint32_t)((sizeof(X1EHfiQueueTable) + (size_t)X1E_HFI_QUEUE_BYTES_EACH * X1E_HFI_Q_NUM + 4095u) & ~4095u))

/* UC region must be 1 MiB aligned and cover queues + SFR */
#define X1E_HFI_UC_REGION_BYTES \
    ((uint32_t)((X1E_HFI_TOTAL_QUEUE_BYTES + X1E_HFI_SFR_BYTES + 0xFFFFFu) & ~0xFFFFFu))

/* =========================================================================
 * HFI Gen2 packet structs & IDs
 * ========================================================================= */
typedef struct X1EHfiMsgHeader {
    uint32_t size;
    uint32_t session_id;
    uint32_t header_id;
    uint32_t reserved[4];
    uint32_t num_packets;
} X1EHfiMsgHeader;

typedef struct X1EHfiPacket {
    uint32_t size;
    uint32_t type;
    uint32_t flags;
    uint32_t payload_info;
    uint32_t port;
    uint32_t packet_id;
    uint32_t reserved[2];
    uint32_t payload[];
} X1EHfiPacket;

typedef struct X1EHfiBuffer {
    uint32_t type;
    uint32_t index;
    uint64_t base_address;
    uint32_t addr_offset;
    uint32_t buffer_size;
    uint32_t data_offset;
    uint32_t data_size;
    uint64_t timestamp;
    uint32_t flags;
    uint32_t reserved[5];
} X1EHfiBuffer;

/* Ports */
#define X1E_HFI_PORT_NONE                   0x00000000u
#define X1E_HFI_PORT_BITSTREAM              0x00000001u
#define X1E_HFI_PORT_RAW                    0x00000002u

/* Payload types */
#define X1E_HFI_PAYLOAD_NONE                0x00000000u
#define X1E_HFI_PAYLOAD_U32                 0x00000001u
#define X1E_HFI_PAYLOAD_S32                 0x00000002u
#define X1E_HFI_PAYLOAD_U64                 0x00000003u
#define X1E_HFI_PAYLOAD_STRUCTURE           0x00000005u
#define X1E_HFI_PAYLOAD_STRING              0x00000007u
#define X1E_HFI_PAYLOAD_Q16                 0x00000008u
#define X1E_HFI_PAYLOAD_U32_ENUM            0x00000009u
#define X1E_HFI_PAYLOAD_32_PACKED           0x0000000Au
#define X1E_HFI_PAYLOAD_U32_ARRAY           0x0000000Bu
#define X1E_HFI_PAYLOAD_64_PACKED           0x0000000Du

/* Host & FW flags */
#define X1E_HFI_HOST_FLAG_NONE              0x00000000u
#define X1E_HFI_HOST_FLAG_INTR              0x00000001u
#define X1E_HFI_HOST_FLAG_RESP              0x00000002u
#define X1E_HFI_HOST_FLAG_NON_DISCARD       0x00000004u
#define X1E_HFI_HOST_FLAG_GET_PROP          0x00000008u

#define X1E_HFI_FW_FLAG_SUCCESS             0x00000001u
#define X1E_HFI_FW_FLAG_INFO                0x00000002u
#define X1E_HFI_FW_FLAG_SESSION_ERR         0x00000004u
#define X1E_HFI_FW_FLAG_SYSTEM_ERR          0x00000008u

/* Commands */
#define X1E_HFI_CMD_INIT                    0x01000001u
#define X1E_HFI_CMD_POWER_COLLAPSE          0x01000002u
#define X1E_HFI_CMD_OPEN                    0x01000003u
#define X1E_HFI_CMD_CLOSE                   0x01000004u
#define X1E_HFI_CMD_START                   0x01000005u
#define X1E_HFI_CMD_STOP                    0x01000006u
#define X1E_HFI_CMD_DRAIN                   0x01000007u
#define X1E_HFI_CMD_BUFFER                  0x01000009u
#define X1E_HFI_CMD_SUBSCRIBE_MODE          0x0100000Bu

/* System & Session properties */
#define X1E_HFI_PROP_IMAGE_VERSION          0x03000001u
#define X1E_HFI_PROP_INTRA_FRAME_PC         0x03000002u
#define X1E_HFI_PROP_UBWC_MAX_CHANNELS      0x03000003u
#define X1E_HFI_PROP_UBWC_MAL_LENGTH        0x03000004u
#define X1E_HFI_PROP_UBWC_HBB               0x03000005u
#define X1E_HFI_PROP_UBWC_SWZL_L1           0x03000006u
#define X1E_HFI_PROP_UBWC_SWZL_L2           0x03000007u
#define X1E_HFI_PROP_UBWC_SWZL_L3           0x03000008u
#define X1E_HFI_PROP_UBWC_BANK_SPREAD       0x03000009u

#define X1E_HFI_PROP_CODEC                  0x03000100u
#define X1E_HFI_PROP_COLOR_FORMAT           0x03000101u
#define X1E_HFI_PROP_BITSTREAM_RESOLUTION   0x03000103u
#define X1E_HFI_PROP_LINEAR_STRIDE_SCANLINE 0x03000104u
#define X1E_HFI_PROP_CROP_OFFSETS           0x03000105u
#define X1E_HFI_PROP_PROFILE                0x03000107u
#define X1E_HFI_PROP_LEVEL                  0x03000108u
#define X1E_HFI_PROP_TIER                   0x03000109u
#define X1E_HFI_PROP_STAGE                  0x0300010Au
#define X1E_HFI_PROP_PIPE                   0x0300010Bu
#define X1E_HFI_PROP_FRAME_RATE             0x0300010Cu
#define X1E_HFI_PROP_BIT_DEPTH              0x0300010Fu
#define X1E_HFI_PROP_CABAC_SESSION          0x03000121u
#define X1E_HFI_PROP_BUFFER_HOST_MAX_COUNT  0x03000123u
#define X1E_HFI_PROP_DEBLOCKING_MODE        0x03000129u
#define X1E_HFI_PROP_RATE_CONTROL           0x0300012Au
#define X1E_HFI_PROP_TIME_DELTA_BASED_RC    0x0300012Bu
#define X1E_HFI_PROP_QP_PACKED              0x0300012Eu
#define X1E_HFI_PROP_MIN_QP_PACKED          0x0300012Fu
#define X1E_HFI_PROP_MAX_QP_PACKED          0x03000130u
#define X1E_HFI_PROP_IR_RANDOM_PERIOD       0x03000131u
#define X1E_HFI_PROP_TOTAL_BITRATE          0x0300013Bu
#define X1E_HFI_PROP_REQUEST_SYNC_FRAME     0x03000145u
#define X1E_HFI_PROP_MAX_GOP_FRAMES         0x03000146u
#define X1E_HFI_PROP_MAX_B_FRAMES           0x03000147u
#define X1E_HFI_PROP_SEQ_HEADER_MODE        0x03000149u
#define X1E_HFI_PROP_FLIP                   0x0300014Cu
#define X1E_HFI_PROP_SIGNAL_COLOR_INFO      0x03000155u
#define X1E_HFI_PROP_PICTURE_TYPE           0x03000162u
#define X1E_HFI_PROP_RAW_RESOLUTION         0x03000178u
#define X1E_HFI_PROP_TOTAL_PEAK_BITRATE     0x0300017Cu
#define X1E_HFI_PROP_COMV_BUFFER_COUNT      0x03000193u

/* Subscribe modes */
#define X1E_HFI_MODE_PSC                    0x00000001u
#define X1E_HFI_MODE_PROPERTY               0x00000002u

/* Codecs & Color Formats */
#define X1E_HFI_CODEC_ENC_AVC               2u
#define X1E_HFI_CODEC_ENC_HEVC              4u
#define X1E_HFI_COLOR_FMT_NV12              1u

/* Rate control & seq header & sync request */
#define X1E_HFI_RC_VBR_CFR                  0u
#define X1E_HFI_RC_CBR_CFR                  1u
#define X1E_HFI_RC_OFF                      3u
#define X1E_HFI_RC_CBR_VFR                  4u
#define X1E_HFI_SEQ_HDR_JOINED_1ST          2u
#define X1E_HFI_SEQ_HDR_PREFIX_SYNC         4u
#define X1E_HFI_SYNC_REQ_WITHOUT_SEQ_HDR    1u
#define X1E_HFI_SYNC_REQ_WITH_SEQ_HDR       2u

/* Picture types */
#define X1E_HFI_PIC_IDR                     0x00000001u
#define X1E_HFI_PIC_P                       0x00000002u
#define X1E_HFI_PIC_B                       0x00000004u
#define X1E_HFI_PIC_I                       0x00000008u

/* Buffer types & flags */
#define X1E_HFI_BUF_BITSTREAM               1u
#define X1E_HFI_BUF_RAW                     2u
#define X1E_HFI_BUF_DPB                     6u
#define X1E_HFI_BUF_BIN                     7u
#define X1E_HFI_BUF_LINE                    8u
#define X1E_HFI_BUF_ARP                     9u
#define X1E_HFI_BUF_COMV                    10u
#define X1E_HFI_BUF_NON_COMV                11u
#define X1E_HFI_BUF_VPSS                    13u

#define X1E_HFI_BUF_FLAG_RELEASE            0x00000001u
#define X1E_HFI_BUF_FLAG_CB_NON_SECURE      0x00000200u
#define X1E_HFI_BUF_FW_FLAG_RELEASE_DONE    0x00000001u

/* Error ranges */
#define X1E_HFI_SESSION_ERR_BEGIN           0x04000000u
#define X1E_HFI_SESSION_ERR_END             0x04FFFFFFu
#define X1E_HFI_SYSTEM_ERR_BEGIN            0x05000000u
#define X1E_HFI_SYSTEM_ERR_END              0x05FFFFFFu

/* =========================================================================
 * Ring Queue handle & Builder/Parser APIs
 * ========================================================================= */
typedef struct X1EHfiQueueCtx {
    volatile uint8_t *base_va;   /* CPU VA of queue table + 3 queues (X1E_HFI_TOTAL_QUEUE_BYTES) */
    uint32_t          base_iova; /* VPU IOVA (must be in Non-Pixel aperture, 4K aligned) */
    volatile uint32_t *sfr_va;   /* CPU VA of 4 KiB SFR */
    uint32_t          sfr_iova;  /* VPU IOVA of 4 KiB SFR (within UC region) */
} X1EHfiQueueCtx;

typedef struct X1EHfiBuilder {
    uint8_t  *buf;
    uint32_t  cap;
    bool      ok;
} X1EHfiBuilder;

typedef struct X1EHfiEncBufSizes {
    uint32_t stride_y;
    uint32_t scanline_y;
    uint32_t raw_bytes;
    uint32_t bitstream_bytes;
    uint32_t arp_bytes;
    uint32_t vpss_bytes;
    uint32_t bin_bytes;
    uint32_t comv_bytes;
    uint32_t non_comv_bytes;
    uint32_t line_bytes;
    uint32_t dpb_bytes;      /* aggregate VPU33 recon/DPB buffer (refs+3, single queued buffer) */
    uint32_t dpb_count;      /* 1 aggregate buffer */
} X1EHfiEncBufSizes;

typedef struct X1EHfiParsedMsg {
    uint32_t session_id;
    uint32_t header_id;
    bool     has_sys_init;
    bool     sys_init_ok;
    bool     has_sys_err;
    uint32_t sys_err_type;
    bool     has_session_err;
    uint32_t session_err_type;
    bool     has_open_done;
    bool     open_ok;
    uint32_t started_ports;
    bool     has_stop_done;
    uint32_t stop_port;
    bool     has_close_done;
    bool     has_raw_done;
    X1EHfiBuffer raw;
    bool     has_buf_done;
    X1EHfiBuffer buf;
    uint32_t buf_port;
    uint32_t picture_type;
    char     fw_version[128];
} X1EHfiParsedMsg;

/* Queue operations */
void x1e_hfi_queues_init(const X1EHfiQueueCtx *ctx);
int  x1e_hfi_queue_push_cmd(const X1EHfiQueueCtx *ctx, const void *msg, uint32_t bytes);
int  x1e_hfi_queue_pop(const X1EHfiQueueCtx *ctx, uint32_t qid, void *out, uint32_t cap);

/* Message builder */
void     x1e_hfi_msg_begin(X1EHfiBuilder *b, uint8_t *buf, uint32_t cap,
                           uint32_t session_id, uint32_t header_id);
void     x1e_hfi_msg_add(X1EHfiBuilder *b, uint32_t type, uint32_t flags,
                         uint32_t payload_info, uint32_t port, uint32_t packet_id,
                         const void *payload, uint32_t payload_bytes);
uint32_t x1e_hfi_msg_finish(const X1EHfiBuilder *b);

/* High-level system & encoder packet builders */
uint32_t x1e_hfi_build_sys_init(uint8_t *buf, uint32_t cap, uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_image_version(uint8_t *buf, uint32_t cap, uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_session_open(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                    uint32_t codec, uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_session_prop_u32(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                        uint32_t prop_id, uint32_t port, uint32_t payload_info,
                                        uint32_t val, uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_session_prop_u32x2(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                          uint32_t prop_id, uint32_t port, uint32_t payload_info,
                                          uint32_t v0, uint32_t v1, uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_session_cmd_none(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                        uint32_t cmd_id, uint32_t port,
                                        uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_subscribe_props(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                       uint32_t port, const uint32_t *props, uint32_t count,
                                       uint32_t *hdr_id, uint32_t *pkt_id);
uint32_t x1e_hfi_build_queue_buf(uint8_t *buf, uint32_t cap, uint32_t session_id,
                                 uint32_t port, const X1EHfiBuffer *hbuf, bool release,
                                 uint32_t *hdr_id, uint32_t *pkt_id);

/* Message parser */
bool x1e_hfi_parse_msg(const void *msg, uint32_t bytes, X1EHfiParsedMsg *out);

/* Conservative 4K-aligned VPU33 encoder buffer sizing */
void x1e_hfi_calc_enc_buf_sizes(uint32_t width, uint32_t height, bool is_hevc,
                                uint32_t num_pipes, X1EHfiEncBufSizes *out);

/* =========================================================================
 * 解码器（D0 准备）：常量与缓冲尺寸。
 * 来源：research/2026-12-12-x1e-537/vpu33-decoder-spec.md（净室规格，公式为重新表述的
 * 数学关系，未复制 Linux iris / UniXNU 代码）。尺寸公式属【推断】，须在 D0 用固件
 * debug queue 的 calculated/assigned 日志与 Linux 黑盒 sizeimage 校准；RAW 公式已与
 * 本机 Linux 硬解 720p=1413120 / 1080p=3133440 字节【实测】一致。
 * ========================================================================= */
#define X1E_HFI_CMD_RESUME                  0x01000008u
#define X1E_HFI_CMD_SETTINGS_CHANGE         0x0100000Cu
#define X1E_HFI_CMD_PAUSE                   0x01000011u

#define X1E_HFI_PROP_CODED_FRAMES           0x03000120u
#define X1E_HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT 0x03000124u
#define X1E_HFI_PROP_PIC_ORDER_CNT_TYPE     0x03000128u
#define X1E_HFI_PROP_DECODE_ORDER_OUTPUT    0x0300015Bu
#define X1E_HFI_PROP_DEC_DEFAULT_HEADER     0x03000168u
#define X1E_HFI_PROP_DEC_START_FROM_RAP     0x03000169u
#define X1E_HFI_PROP_NO_OUTPUT              0x0300016Au
#define X1E_HFI_PROP_WORST_COMPRESSION_RATIO 0x03000174u
#define X1E_HFI_PROP_WORST_COMPLEXITY_FACTOR 0x03000175u
#define X1E_HFI_PROP_AV1_FILM_GRAIN_PRESENT 0x03000180u
#define X1E_HFI_PROP_AV1_SUPER_BLOCK_ENABLED 0x03000181u
#define X1E_HFI_PROP_AV1_OP_POINT           0x03000182u
#define X1E_HFI_PROP_OPB_ENABLE             0x03000184u
#define X1E_HFI_PROP_AV1_DRAP_CONFIG        0x03000189u
#define X1E_HFI_PROP_UBWC_STRIDE_SCANLINE   0x03000190u

#define X1E_HFI_CODEC_DEC_AVC               1u
#define X1E_HFI_CODEC_DEC_HEVC              3u
#define X1E_HFI_CODEC_DEC_VP9               5u
#define X1E_HFI_CODEC_DEC_AV1               7u
#define X1E_HFI_COLOR_FMT_P010              3u

#define X1E_HFI_BUF_PARTIAL                 5u
#define X1E_HFI_BUF_PERSIST                 12u
#define X1E_HFI_BUF_FW_FLAG_READONLY        0x00000010u
#define X1E_HFI_BUF_FW_FLAG_LAST            0x10000000u
#define X1E_HFI_BUF_FW_FLAG_PSC_LAST        0x20000000u

#define X1E_HFI_PIC_CRA                     0x00000010u
#define X1E_HFI_PIC_BLA                     0x00000020u
#define X1E_HFI_PIC_NOSHOW                  0x00000040u

#define X1E_HFI_INFO_UNSUPPORTED            0x06000001u
#define X1E_HFI_INFO_DATA_CORRUPT           0x06000002u
#define X1E_HFI_INFO_BUFFER_OVERFLOW        0x06000004u
#define X1E_HFI_INFO_DRAIN_LAST             0x06000006u
#define X1E_HFI_INFO_PSC_LAST               0x06000007u

typedef struct X1EHfiDecBufSizes {
    uint32_t stride;          /* RAW 行字节数（NV12: A(w,128)；P010: A(2w,256)） */
    uint32_t scanline_y;      /* A(h,32) */
    uint32_t scanline_uv;     /* A(ceil(h/2),16) */
    uint32_t uv_offset;       /* stride * scanline_y */
    uint32_t raw_bytes;       /* 每个输出（OPB）缓冲 */
    uint32_t dpb_bytes;       /* 每个 DPB 缓冲（QC08C / QC10C） */
    uint32_t bin_bytes;
    uint32_t comv_bytes;      /* 已含 N 份 + 512 */
    uint32_t non_comv_bytes;
    uint32_t line_bytes;
    uint32_t partial_bytes;   /* 仅 AV1 IBC 使用，其余编码为 0 */
    uint32_t persist_bytes;
    uint32_t bitstream_bytes; /* 每个输入槽（<=4K） */
    uint64_t total_bytes;     /* 2 输入槽 + PERSIST + 一代 scratch + N*(DPB+RAW)，均按 4K 对齐累计 */
} X1EHfiDecBufSizes;

/* width/height 取首个 PSC 回报的 BITSTREAM_RESOLUTION；min_out = FW_MIN_OUTPUT_COUNT（0 时按 4） */
bool x1e_hfi_calc_dec_buf_sizes(uint32_t codec, uint32_t width, uint32_t height,
                                uint32_t bit_depth, uint32_t min_out, X1EHfiDecBufSizes *out);

/* Helper: pack HFI_PROP_SIGNAL_COLOR_INFO for BT.709 / Full or Limited range */
uint32_t x1e_hfi_pack_color_info(uint32_t matrix, uint32_t transfer, uint32_t primaries,
                                 bool full_range);

#ifdef __cplusplus
}
#endif

#endif /* X1E_VPU33_HFI_H */
