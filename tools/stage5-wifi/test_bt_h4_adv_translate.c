// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host unit test for the Broadcom multi-advertising VSC translation in
// X1EBtH4: setup commands are rewritten to standard HCI LE advertising
// commands and the controller Command Complete is rewritten back to the
// original Broadcom opcode expected by Apple's bluetoothd.

#include "X1EBtH4.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAMES 32
#define MAX_FRAME_LEN 256

struct frame_log {
    size_t count;
    size_t lens[MAX_FRAMES];
    uint8_t data[MAX_FRAMES][MAX_FRAME_LEN];
};

struct mock_ctx {
    struct frame_log uart_tx;
    struct frame_log host_rx;
    uint64_t now_ms;
};

static int g_checks = 0;
#define CHECK(cond)                                                               \
    do {                                                                          \
        g_checks++;                                                               \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static int mock_emit_uart(void *ctx, const uint8_t *data, size_t len)
{
    struct mock_ctx *m = (struct mock_ctx *)ctx;
    CHECK(m->uart_tx.count < MAX_FRAMES);
    CHECK(len <= MAX_FRAME_LEN);
    memcpy(m->uart_tx.data[m->uart_tx.count], data, len);
    m->uart_tx.lens[m->uart_tx.count] = len;
    m->uart_tx.count++;
    return 0;
}

static int mock_emit_host(void *ctx, const uint8_t *data, size_t len)
{
    struct mock_ctx *m = (struct mock_ctx *)ctx;
    CHECK(m->host_rx.count < MAX_FRAMES);
    CHECK(len <= MAX_FRAME_LEN);
    memcpy(m->host_rx.data[m->host_rx.count], data, len);
    m->host_rx.lens[m->host_rx.count] = len;
    m->host_rx.count++;
    return 0;
}

static uint64_t mock_now_ms(void *ctx)
{
    return ((struct mock_ctx *)ctx)->now_ms;
}

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void feed_cc(struct x1e_bt_h4 *h4, uint16_t opcode, uint8_t status)
{
    uint8_t cc[7] = {
        0x04u, 0x0Eu, 0x04u, 0x01u,
        (uint8_t)(opcode & 0xFFu), (uint8_t)(opcode >> 8), status
    };
    x1e_bt_h4_feed_rx(h4, cc, sizeof(cc));
}

static void init_fixture(struct x1e_bt_h4 *h4, struct mock_ctx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    struct x1e_bt_h4_ops ops = {
        .ctx = ctx,
        .emit_to_uart = mock_emit_uart,
        .emit_to_host = mock_emit_host,
        .now_ms = mock_now_ms,
        .trace = NULL,
        .lock_rules = NULL,
        .unlock_rules = NULL,
    };
    x1e_bt_h4_init(h4, &ops, true, true, false);
}

static void test_create_multi_adv_instance_synth(void)
{
    struct x1e_bt_h4 h4;
    struct mock_ctx ctx;
    init_fixture(&h4, &ctx);

    const uint8_t create[11] = {
        0x01u, 0x48u, 0xFDu, 0x07u,
        0x01u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0xC6u
    };
    x1e_bt_h4_feed_tx(&h4, create, sizeof(create));

    // Handled entirely by the shim; nothing is sent to the controller.
    CHECK(ctx.uart_tx.count == 0u);
    CHECK(ctx.host_rx.count == 1u);
    CHECK(ctx.host_rx.lens[0] == 8u);
    CHECK(ctx.host_rx.data[0][1] == 0x0Eu);
    CHECK(ctx.host_rx.data[0][2] == 0x05u);
    CHECK(rd_le16(ctx.host_rx.data[0] + 4u) == 0xFD48u);
    CHECK(ctx.host_rx.data[0][6] == 0x00u);
    CHECK(ctx.host_rx.data[0][7] == 0x00u);
}

static void test_translate_adv_params(void)
{
    struct x1e_bt_h4 h4;
    struct mock_ctx ctx;
    init_fixture(&h4, &ctx);

    // Seed a random address + address type from CreateMultiAdvInst.
    const uint8_t create[11] = {
        0x01u, 0x48u, 0xFDu, 0x07u,
        0x01u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0xC6u
    };
    x1e_bt_h4_feed_tx(&h4, create, sizeof(create));
    CHECK(ctx.host_rx.count == 1u);
    ctx.host_rx.count = 0u;

    // Captured from ASUS BCM20702 multi-advertising setup.
    const uint8_t params[12] = {
        0x01u, 0x4Au, 0xFDu, 0x08u,
        0x00u, 0x22u, 0x01u, 0x22u, 0x01u, 0x00u, 0x07u, 0x00u
    };
    x1e_bt_h4_feed_tx(&h4, params, sizeof(params));

    CHECK(ctx.uart_tx.count == 1u);
    CHECK(ctx.uart_tx.lens[0] == 19u);
    CHECK(rd_le16(ctx.uart_tx.data[0] + 1u) == 0x2006u);
    CHECK(ctx.uart_tx.data[0][3] == 15u);
    CHECK(rd_le16(ctx.uart_tx.data[0] + 4u) == 0x0122u);
    CHECK(rd_le16(ctx.uart_tx.data[0] + 6u) == 0x0122u);
    CHECK(ctx.uart_tx.data[0][8] == 0x00u);  // ADV_IND
    CHECK(ctx.uart_tx.data[0][9] == 0x01u);  // random address from fd48
    CHECK(ctx.uart_tx.data[0][10] == 0x00u);
    for (size_t i = 11u; i < 17u; i++)
        CHECK(ctx.uart_tx.data[0][i] == 0x00u);
    CHECK(ctx.uart_tx.data[0][17] == 0x07u);
    CHECK(ctx.uart_tx.data[0][18] == 0x00u);

    // Host still waits for the vendor command completion.
    CHECK(ctx.host_rx.count == 0u);
    feed_cc(&h4, 0x2006u, 0x00u);
    CHECK(ctx.host_rx.count == 1u);
    CHECK(ctx.host_rx.lens[0] == 7u);
    CHECK(ctx.host_rx.data[0][1] == 0x0Eu);
    CHECK(rd_le16(ctx.host_rx.data[0] + 4u) == 0xFD4Au);
    CHECK(ctx.host_rx.data[0][6] == 0x00u);
    CHECK(!h4.translate_pending);
}

static void test_translate_adv_data_and_enable(void)
{
    struct x1e_bt_h4 h4;
    struct mock_ctx ctx;
    init_fixture(&h4, &ctx);
    h4.random_addr_set = true;

    uint8_t data_cmd[4 + 33];
    memset(data_cmd, 0xA5, sizeof(data_cmd));
    data_cmd[0] = 0x01u;
    data_cmd[1] = 0x4Bu;
    data_cmd[2] = 0xFDu;
    data_cmd[3] = 33u;
    data_cmd[4] = 0x00u; // instance
    data_cmd[5] = 0x03u; // data length
    data_cmd[6] = 0x02u; // flags AD type
    data_cmd[7] = 0x01u;
    data_cmd[8] = 0x06u;
    x1e_bt_h4_feed_tx(&h4, data_cmd, sizeof(data_cmd));

    CHECK(ctx.uart_tx.count == 1u);
    CHECK(ctx.uart_tx.lens[0] == 36u);
    CHECK(rd_le16(ctx.uart_tx.data[0] + 1u) == 0x2008u);
    CHECK(ctx.uart_tx.data[0][3] == 32u);
    CHECK(ctx.uart_tx.data[0][4] == 0x03u);
    CHECK(ctx.uart_tx.data[0][5] == 0x02u);
    CHECK(ctx.uart_tx.data[0][6] == 0x01u);
    CHECK(ctx.uart_tx.data[0][7] == 0x06u);
    CHECK(ctx.uart_tx.data[0][8] == 0x00u);
    feed_cc(&h4, 0x2008u, 0x00u);
    CHECK(ctx.host_rx.count == 1u);
    CHECK(ctx.host_rx.lens[0] == 7u);
    CHECK(rd_le16(ctx.host_rx.data[0] + 4u) == 0xFD4Bu);
    CHECK(ctx.host_rx.data[0][6] == 0x00u);

    ctx.host_rx.count = 0u;
    const uint8_t enable[11] = {
        0x01u, 0x4Du, 0xFDu, 0x07u,
        0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    x1e_bt_h4_feed_tx(&h4, enable, sizeof(enable));
    CHECK(ctx.uart_tx.count == 2u);
    CHECK(ctx.uart_tx.lens[1] == 5u);
    CHECK(rd_le16(ctx.uart_tx.data[1] + 1u) == 0x200Au);
    CHECK(ctx.uart_tx.data[1][3] == 1u);
    CHECK(ctx.uart_tx.data[1][4] == 1u);
    feed_cc(&h4, 0x200Au, 0x00u);
    CHECK(ctx.host_rx.count == 1u);
    CHECK(ctx.host_rx.lens[0] == 7u);
    CHECK(rd_le16(ctx.host_rx.data[0] + 4u) == 0xFD4Du);
    CHECK(ctx.host_rx.data[0][6] == 0x00u);
}

static void test_translate_error_status_passthrough(void)
{
    struct x1e_bt_h4 h4;
    struct mock_ctx ctx;
    init_fixture(&h4, &ctx);
    h4.random_addr_set = true;

    const uint8_t enable_off[11] = {
        0x01u, 0x4Du, 0xFDu, 0x07u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    x1e_bt_h4_feed_tx(&h4, enable_off, sizeof(enable_off));
    CHECK(ctx.uart_tx.count == 1u);
    CHECK(ctx.uart_tx.data[0][4] == 0x00u);
    feed_cc(&h4, 0x200Au, 0x0Cu);
    CHECK(ctx.host_rx.count == 1u);
    CHECK(ctx.host_rx.lens[0] == 7u);
    CHECK(rd_le16(ctx.host_rx.data[0] + 4u) == 0xFD4Du);
    CHECK(ctx.host_rx.data[0][6] == 0x0Cu);
}

int main(void)
{
    test_create_multi_adv_instance_synth();
    test_translate_adv_params();
    test_translate_adv_data_and_enable();
    test_translate_error_status_passthrough();
    printf("PASS: test_bt_h4_adv_translate (%d checks)\n", g_checks);
    return 0;
}
