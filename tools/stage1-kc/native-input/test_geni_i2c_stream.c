/* SPDX-License-Identifier: MIT */
/*
 * Host regression test for the streaming GENI FIFO write path used before
 * every I2C-HID descriptor read.  The model deliberately drains TX FIFO
 * words before it raises DONE, which reproduces the ASUS boot failure where
 * an empty FIFO was misclassified as a short write.
 */
#include "geni-i2c.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct geni_model {
    uint32_t reg[GENI_WINDOW_BYTES / sizeof(uint32_t)];
    uint32_t now_us;
    uint32_t tx_words[64];
    uint32_t tx_count;
    uint32_t expected_words;
    uint32_t written_words;
    uint32_t queued_words;
    uint32_t done_countdown;
    uint32_t irq;
    int active;
};

static uint32_t model_read32(void *ctx, uint32_t offset)
{
    struct geni_model *m = (struct geni_model *)ctx;
    switch (offset) {
    case GENI_STATUS:
        return m->active ? GENI_M_ACTIVE : 0u;
    case GENI_IF_DISABLE_RO:
        return 0u;
    case GENI_FW_REVISION_RO:
        return (GENI_PROTOCOL_I2C << 8) | 0x54u;
    case GENI_HW_PARAM_0:
    case GENI_HW_PARAM_1:
        return (32u << 24) | (16u << 16);
    case GENI_M_IRQ_STATUS:
        if (!m->active)
            return m->irq;
        if (m->queued_words) {
            /* Words left RAM, but the serial engine is still transmitting. */
            m->queued_words = 0u;
            return 0u;
        }
        if (m->written_words < m->expected_words)
            return 0u;
        if (m->done_countdown > 1u) {
            --m->done_countdown;
            return 0u;
        }
        if (m->done_countdown == 1u) {
            m->done_countdown = 0u;
            m->active = 0;
            m->irq |= GENI_IRQ_DONE;
        }
        return m->irq;
    case GENI_TX_FIFO_STATUS:
        return m->queued_words;
    case GENI_RX_FIFO_STATUS:
        return 0u;
    default:
        return m->reg[offset / 4u];
    }
}

static void model_write32(void *ctx, uint32_t offset, uint32_t value)
{
    struct geni_model *m = (struct geni_model *)ctx;
    m->reg[offset / 4u] = value;
    switch (offset) {
    case GENI_M_CMD0: {
        const uint32_t len = m->reg[GENI_I2C_TX_TRANS_LEN / 4u];
        m->tx_count = 0u;
        m->written_words = 0u;
        m->queued_words = 0u;
        m->expected_words = (len + 3u) / 4u;
        m->done_countdown = 2u;
        m->irq = 0u;
        m->active = 1;
        break;
    }
    case GENI_TX_FIFO:
        assert(m->tx_count < sizeof(m->tx_words) / sizeof(m->tx_words[0]));
        m->tx_words[m->tx_count++] = value;
        ++m->queued_words;
        ++m->written_words;
        break;
    case GENI_M_IRQ_CLEAR:
        m->irq &= ~value;
        break;
    default:
        break;
    }
}

static uint64_t model_now_us(void *ctx)
{
    return ((struct geni_model *)ctx)->now_us;
}

static void model_delay_us(void *ctx, uint32_t us)
{
    ((struct geni_model *)ctx)->now_us += us;
}

static void begin_model(struct geni_model *m)
{
    memset(m, 0, sizeof(*m));
    m->reg[GENI_SER_M_CLK_CFG / 4u] = 0x71u;
    m->reg[GENI_TX_PACKING_CFG0 / 4u] = GENI_PACKING_CFG0;
    m->reg[GENI_TX_PACKING_CFG1 / 4u] = GENI_PACKING_CFG1;
    m->reg[GENI_RX_PACKING_CFG0 / 4u] = GENI_PACKING_CFG0;
    m->reg[GENI_RX_PACKING_CFG1 / 4u] = GENI_PACKING_CFG1;
}

int main(void)
{
    struct geni_model m;
    struct geni_i2c bus;
    const struct geni_i2c_io io = {
        &m, model_read32, model_write32, model_now_us, model_delay_us,
    };

    begin_model(&m);
    assert(geni_i2c_start(&bus, &io, 400000u, GENI_I2C_IRQ_MASKED) == GENI_I2C_OK);

    /*
     * Two-byte register selector: queued FIFO drains before DONE.  This
     * exact state previously returned GENI_I2C_SHORT and prevented every
     * I2C-HID descriptor read.
     */
    const uint8_t selector[2] = {0x00u, 0x01u};
    assert(geni_i2c_write(&bus, 0x3au, selector, sizeof(selector), 1) == GENI_I2C_OK);
    assert(m.tx_count == 1u && m.tx_words[0] == 0x00000100u);
    assert(bus.stats.shorts == 0u && bus.stats.ok == 1u);

    /*
     * 66-byte ASUS feature/output write is 17 FIFO words, larger than this
     * controller's 16-word TX FIFO, and must stream after words are consumed.
     */
    uint8_t large[66];
    for (uint32_t i = 0; i < sizeof(large); ++i)
        large[i] = (uint8_t)(i * 3u + 1u);
    assert(geni_i2c_write(&bus, 0x3au, large, sizeof(large), 0) == GENI_I2C_OK);
    assert(m.tx_count == 17u);
    for (uint32_t i = 0; i < sizeof(large); ++i)
        assert(((m.tx_words[i / 4u] >> (8u * (i % 4u))) & 0xffu) == large[i]);
    assert(bus.stats.shorts == 0u && bus.stats.ok == 2u);
    assert(geni_i2c_stop(&bus) == GENI_I2C_OK);

    printf("PASS: GENI I2C streaming write (2-byte selector + 66-byte FIFO overflow)\n");
    return 0;
}
