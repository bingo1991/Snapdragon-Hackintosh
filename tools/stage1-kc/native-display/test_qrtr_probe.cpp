// SPDX-License-Identifier: MIT
// Host ASan/UBSan unit test for X1EQrtrProbe.h + QcomGlink.c end-to-end IPCRTR late-open & enumeration.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "QcomGlink.h"
#include "X1EQrtrProbe.h"

namespace {

struct WireCapture {
    uint8_t pkts[16][512];
    uint32_t lens[16];
    uint32_t count;
    int failFirst;
};

int captureSend(void *ctx, const uint8_t *frame, uint32_t len)
{
    auto *w = static_cast<WireCapture *>(ctx);
    if (w->failFirst > 0) {
        w->failFirst--;
        return -1;
    }
    assert(w->count < 16u && len <= sizeof(w->pkts[0]));
    memcpy(w->pkts[w->count], frame, len);
    w->lens[w->count++] = len;
    return 0;
}

uint32_t makePacket(uint8_t *out, uint32_t ver, uint32_t type,
                    uint32_t srcNode, uint32_t srcPort, uint32_t confirm,
                    uint32_t dstNode, uint32_t dstPort,
                    const uint8_t *payload, uint32_t size)
{
    x1e_qrtr::wr32(out + 0, ver);
    x1e_qrtr::wr32(out + 4, type);
    x1e_qrtr::wr32(out + 8, srcNode);
    x1e_qrtr::wr32(out + 12, srcPort);
    x1e_qrtr::wr32(out + 16, confirm);
    x1e_qrtr::wr32(out + 20, size);
    x1e_qrtr::wr32(out + 24, dstNode);
    x1e_qrtr::wr32(out + 28, dstPort);
    if (size > 0u) memcpy(out + 32, payload, size);
    uint32_t padded = (size + 3u) & ~3u;
    if (padded > size) memset(out + 32 + size, 0, padded - size);
    return 32u + padded;
}

uint32_t makeCtrl(uint8_t *out, uint32_t cmd, uint32_t srcNode,
                  uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    uint8_t p[20];
    x1e_qrtr::wr32(p + 0, cmd);
    x1e_qrtr::wr32(p + 4, w0);
    x1e_qrtr::wr32(p + 8, w1);
    x1e_qrtr::wr32(p + 12, w2);
    x1e_qrtr::wr32(p + 16, w3);
    return makePacket(out, 1u, cmd, srcNode, x1e_qrtr::kPortCtrl, 0u,
                      x1e_qrtr::kLocalNode, x1e_qrtr::kPortCtrl, p, sizeof(p));
}

void testUnitStateMachine()
{
    WireCapture w = {};
    w.failFirst = 1; // Simulate QcomGlinkAgain before remote advertises intents

    x1e_qrtr::State s;
    x1e_qrtr::init(&s, captureSend, &w);
    assert(x1e_qrtr::stageCode(&s, false) == 0);
    assert(x1e_qrtr::stageCode(&s, true) == 1);

    // Link UP: first HELLO fails (no remote intent yet), tick() retries and succeeds.
    x1e_qrtr::onLinkState(&s, true);
    assert(s.linkUp == 1u && s.helloSent == 0u && s.txAgain == 1u && w.count == 0u);
    assert(x1e_qrtr::stageCode(&s, true) == 2);

    x1e_qrtr::tick(&s);
    assert(s.helloSent == 1u && s.txOk == 1u && w.count == 1u);
    assert(w.lens[0] == x1e_qrtr::kCtrlFrameBytes);
    assert(x1e_qrtr::rd32(w.pkts[0] + 0) == 1u);
    assert(x1e_qrtr::rd32(w.pkts[0] + 4) == x1e_qrtr::kTypeHello);
    assert(x1e_qrtr::rd32(w.pkts[0] + 32) == x1e_qrtr::kTypeHello);

    // Remote HELLO from ADSP node 5
    uint8_t rx[256];
    uint32_t n = makeCtrl(rx, x1e_qrtr::kTypeHello, 5u, 0, 0, 0, 0);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    assert(s.helloRx == 1u && s.remoteNode == 5u && x1e_qrtr::stageCode(&s, true) == 3);

    // Remote NEW_SERVER announcements (0x42 SERVREG, 0x190 QMI_SNS, update 0x190, EOL)
    n = makeCtrl(rx, x1e_qrtr::kTypeNewServer, 5u, 0x42u, 0x4a01u, 5u, 11u);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    n = makeCtrl(rx, x1e_qrtr::kTypeNewServer, 5u, 0x190u, 0x01u, 5u, 12u);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    n = makeCtrl(rx, x1e_qrtr::kTypeNewServer, 5u, 0x190u, 0x02u, 5u, 12u); // update in place
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    n = makeCtrl(rx, x1e_qrtr::kTypeNewServer, 5u, 0u, 0u, 0u, 0u); // end of listing
    assert(x1e_qrtr::receive(&s, rx, n) == 0);

    assert(s.remoteCount == 2u && s.eolSeen == 1u);
    int idxSns = x1e_qrtr::findRemote(&s, x1e_qrtr::kSvcQmiSnsClient);
    assert(idxSns == 1 && s.remote[idxSns].instance == 0x02u && s.remote[idxSns].port == 12u);

    // Remote NEW_LOOKUP for servloc 0x40
    n = makeCtrl(rx, x1e_qrtr::kTypeNewLookup, 5u, 0x40u, 0x101u, 5u, 20u);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    assert(s.lookupCount == 1u && s.lookups[0].service == 0x40u);

    // Confirm-RX DATA packet produces RESUME_TX
    const uint8_t dummy[4] = { 0xde, 0xad, 0xbe, 0xef };
    n = makePacket(rx, 1u, x1e_qrtr::kTypeData, 5u, 99u, 1u, 1u, 1u, dummy, 4u);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    assert(s.rxData == 1u && s.resumesSent == 1u && w.count == 2u);
    assert(x1e_qrtr::rd32(w.pkts[1] + 4) == x1e_qrtr::kTypeResumeTx);
    assert(x1e_qrtr::rd32(w.pkts[1] + 36) == 5u && x1e_qrtr::rd32(w.pkts[1] + 40) == 99u);

    // DEL_SERVER removes 0x42
    n = makeCtrl(rx, x1e_qrtr::kTypeDelServer, 5u, 0x42u, 0x4a01u, 5u, 11u);
    assert(x1e_qrtr::receive(&s, rx, n) == 0);
    assert(s.remoteCount == 1u && x1e_qrtr::findRemote(&s, 0x42u) == -1);

    // Malformed / non-v1 packets counted without crashing
    assert(x1e_qrtr::receive(&s, rx, 16u) == -1);
    n = makePacket(rx, 3u, x1e_qrtr::kTypeHello, 5u, 0, 0, 1u, 0, dummy, 4u);
    assert(x1e_qrtr::receive(&s, rx, n) == -1);
    assert(s.rxBad == 2u && s.rxVerOther == 1u && s.firstOtherVer == 3u);

    char out[1024];
    size_t len = x1e_qrtr::formatDetailed(&s, true, "glink_ssr IPCRTR", 2u, out, sizeof(out));
    assert(len > 0u && strstr(out, "sns190=1") != nullptr);
    assert(strstr(out, "0x190:0x2@5:12[QMI_SNS]") != nullptr);
    assert(strstr(out, "lookups: 0x40:0x101@5:20") != nullptr);
}

// End-to-end GLINK loopback: ADSP opens 6 channels (including IPCRTR at slot 5),
// host registers IPCRTR late (open_now=0) and completes full QRTR enumeration.
struct GlinkEnd {
    QcomGlink g;
    QcomGlinkChannel *chan;
    x1e_qrtr::State qrtr;
    uint8_t rxStorage[4 * 1024];
    int kicks;
};

void dummyKick(void *ctx) { static_cast<GlinkEnd *>(ctx)->kicks++; }

int hostSend(void *ctx, const uint8_t *frame, uint32_t len)
{
    auto *e = static_cast<GlinkEnd *>(ctx);
    return qcom_glink_send(&e->g, e->chan, frame, len) == QcomGlinkOk ? 0 : -1;
}

void hostState(void *ctx, QcomGlinkChannel *, int up)
{
    auto *e = static_cast<GlinkEnd *>(ctx);
    x1e_qrtr::onLinkState(&e->qrtr, up != 0);
}

void hostRecv(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t len)
{
    auto *e = static_cast<GlinkEnd *>(ctx);
    (void)x1e_qrtr::receive(&e->qrtr, data, len);
}

void adspState(void *, QcomGlinkChannel *, int) {}

void adspRecv(void *ctx, QcomGlinkChannel *ch, const uint8_t *data, uint32_t len)
{
    auto *adsp = static_cast<GlinkEnd *>(ctx);
    assert(len >= 32u && x1e_qrtr::rd32(data + 4) == x1e_qrtr::kTypeHello);
    uint8_t pkt[128];
    uint32_t n = makeCtrl(pkt, x1e_qrtr::kTypeHello, 5u, 0, 0, 0, 0);
    assert(qcom_glink_send(&adsp->g, ch, pkt, n) == QcomGlinkOk);
    n = makeCtrl(pkt, x1e_qrtr::kTypeNewServer, 5u, 0x190u, 0x1u, 5u, 42u);
    assert(qcom_glink_send(&adsp->g, ch, pkt, n) == QcomGlinkOk);
    n = makeCtrl(pkt, x1e_qrtr::kTypeNewServer, 5u, 0u, 0u, 0u, 0u);
    assert(qcom_glink_send(&adsp->g, ch, pkt, n) == QcomGlinkOk);
}

void testGlinkLateOpenE2E()
{
    static uint8_t a2bBuf[8192], b2aBuf[8192];
    uint32_t a2bHead = 0, a2bTail = 0, b2aHead = 0, b2aTail = 0;

    GlinkEnd host = {}, adsp = {};
    QcomGlinkFifo hostTx = { &a2bHead, &a2bTail, a2bBuf, sizeof(a2bBuf) };
    QcomGlinkFifo hostRx = { &b2aHead, &b2aTail, b2aBuf, sizeof(b2aBuf) };
    QcomGlinkFifo adspTx = { &b2aHead, &b2aTail, b2aBuf, sizeof(b2aBuf) };
    QcomGlinkFifo adspRx = { &a2bHead, &a2bTail, a2bBuf, sizeof(a2bBuf) };

    qcom_glink_init(&host.g, hostTx, hostRx, dummyKick, &host);
    qcom_glink_init(&adsp.g, adspTx, adspRx, dummyKick, &adsp);

    // ADSP opens 5 other channels + IPCRTR (tests expanded 8-slot pending opens & 256B unknown_names)
    static uint8_t adspDummyStorage[6][1024];
    const QcomGlinkClient dummyCli = { adspState, nullptr };
    const QcomGlinkClient adspQrtrCli = { adspState, adspRecv };
    const char *others[5] = {
        "glink_ssr", "LOOPBACK_CTL_LPASS", "APPS_ADSP_PWR_LMTS_GLINK_PORT",
        "PMIC_LOGS_ADSP_APPS", "fastrpcglink-apps-dsp"
    };
    for (int i = 0; i < 5; ++i) {
        assert(qcom_glink_channel(&adsp.g, others[i], 512u, 1u, adspDummyStorage[i], &dummyCli, &adsp, 1) != nullptr);
    }
    adsp.chan = qcom_glink_channel(&adsp.g, "IPCRTR", 1024u, 4u, adsp.rxStorage, &adspQrtrCli, &adsp, 1);
    assert(adsp.chan != nullptr);

    // Pump GLINK before host registers IPCRTR -> IPCRTR sits in host.g.pending[]
    for (int r = 0; r < 6; ++r) {
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }
    assert(host.g.version_agreed == 1u);
    assert(host.g.unknown_opens == 6u);
    assert(strstr(host.g.unknown_names, "fastrpcglink-apps-dsp") != nullptr);
    assert(strstr(host.g.unknown_names, "IPCRTR") != nullptr);

    // Host dynamically registers IPCRTR late (like sysctl -w debug.x1e_qrtr_probe=1)
    x1e_qrtr::init(&host.qrtr, hostSend, &host);
    const QcomGlinkClient hostCli = { hostState, hostRecv };
    host.chan = qcom_glink_channel(&host.g, "IPCRTR", 1024u, 4u, host.rxStorage, &hostCli, &host, 0);
    assert(host.chan != nullptr && host.g.late_opens == 1u);

    for (int r = 0; r < 12; ++r) {
        qcom_glink_poll(&host.g);
        x1e_qrtr::tick(&host.qrtr);
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }

    assert(host.qrtr.linkUp == 1u);
    assert(host.qrtr.helloSent == 1u);
    assert(host.qrtr.helloRx == 1u);
    assert(host.qrtr.remoteNode == 5u);
    assert(host.qrtr.eolSeen == 1u);
    assert(host.qrtr.remoteCount == 1u);
    assert(x1e_qrtr::findRemote(&host.qrtr, 0x190u) == 0);
    assert(host.qrtr.remote[0].port == 42u);
}

// Verify upstream qcom_glink_native deferred-intent pattern:
// When ADSP opens IPCRTR and immediately tries to send QRTR HELLO before the host's
// receive endpoint is ready, GLINK must withhold local RX intent grants (and refuse
// early RX_INTENT_REQ with rx_not_ready_refusals > 0) so ZERO packets are dropped.
// Once the host calls qcom_glink_channel_rx_ready(), intents are advertised and the
// ADSP's HELLO + NEW_SERVER arrive losslessly.
void testGlinkDeferredIntentNoHelloDrop()
{
    static uint8_t a2bBuf[8192], b2aBuf[8192];
    uint32_t a2bHead = 0, a2bTail = 0, b2aHead = 0, b2aTail = 0;

    GlinkEnd host = {}, adsp = {};
    QcomGlinkFifo hostTx = { &a2bHead, &a2bTail, a2bBuf, sizeof(a2bBuf) };
    QcomGlinkFifo hostRx = { &b2aHead, &b2aTail, b2aBuf, sizeof(b2aBuf) };
    QcomGlinkFifo adspTx = { &b2aHead, &b2aTail, b2aBuf, sizeof(b2aBuf) };
    QcomGlinkFifo adspRx = { &a2bHead, &a2bTail, a2bBuf, sizeof(a2bBuf) };

    qcom_glink_init(&host.g, hostTx, hostRx, dummyKick, &host);
    qcom_glink_init(&adsp.g, adspTx, adspRx, dummyKick, &adsp);

    const QcomGlinkClient adspCli = { adspState, adspRecv };
    adsp.chan = qcom_glink_channel(&adsp.g, "IPCRTR", 1024u, 4u, adsp.rxStorage, &adspCli, &adsp, 1);
    assert(adsp.chan != nullptr);

    x1e_qrtr::init(&host.qrtr, hostSend, &host);
    // Use a separate client callback that waits for rx_ready before initiating QRTR HELLO
    const QcomGlinkClient hostCli = { nullptr, hostRecv };
    host.chan = qcom_glink_channel(&host.g, "IPCRTR", 1024u, 4u, host.rxStorage, &hostCli, &host, 0);
    assert(host.chan != nullptr);
    qcom_glink_channel_defer_rx(host.chan, 1);

    // Handshake link & channel open while host RX is still NOT ready.
    for (int r = 0; r < 6; ++r) {
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }
    assert(host.chan->up == 1u && adsp.chan->up == 1u);

    // ADSP attempts to send QRTR HELLO right away -> must fail with QcomGlinkAgain (no host intent yet!)
    uint8_t helloPkt[64];
    uint32_t hlen = makeCtrl(helloPkt, x1e_qrtr::kTypeHello, 5u, 0, 0, 0, 0);
    assert(qcom_glink_send(&adsp.g, adsp.chan, helloPkt, hlen) == QcomGlinkAgain);
    // Poll so ADSP's RX_INTENT_REQ reaches host -> host must refuse because !rx_ready
    for (int r = 0; r < 4; ++r) {
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }
    assert(host.chan->rx_not_ready_refusals >= 1u);
    assert(host.g.dropped == 0u && host.qrtr.helloRx == 0u);

    // Now host endpoint becomes ready and signals qcom_glink_channel_rx_ready()
    qcom_glink_channel_rx_ready(&host.g, host.chan);
    for (int r = 0; r < 4; ++r) {
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }
    // ADSP retries HELLO and succeeds immediately -> host receives HELLO cleanly with 0 drops
    assert(qcom_glink_send(&adsp.g, adsp.chan, helloPkt, hlen) == QcomGlinkOk);
    for (int r = 0; r < 6; ++r) {
        qcom_glink_poll(&adsp.g);
        qcom_glink_poll(&host.g);
    }
    assert(host.g.dropped == 0u);
    assert(host.qrtr.helloRx == 1u && host.qrtr.remoteNode == 5u);
}

void testServlocResponder()
{
    WireCapture tx = {};
    x1e_qrtr::State st;
    x1e_qrtr::init(&st, captureSend, &tx);
    st.servlocEnabled = 1u;
    x1e_qrtr::onLinkState(&st, true);
    assert(tx.count == 1u); // HELLO

    uint8_t hello[64];
    uint32_t hlen = makeCtrl(hello, x1e_qrtr::kTypeHello, 5u, 0, 0, 0, 0);
    assert(x1e_qrtr::receive(&st, hello, hlen) == 0);
    assert(st.servlocAnnounced == 1u);
    assert(tx.count == 2u);
    assert(x1e_qrtr::rd32(tx.pkts[1] + 4u) == x1e_qrtr::kTypeNewServer);
    assert(x1e_qrtr::rd32(tx.pkts[1] + 36u) == x1e_qrtr::kSvcServloc);
    assert(x1e_qrtr::rd32(tx.pkts[1] + 40u) == x1e_qrtr::kServlocInstance);
    assert(x1e_qrtr::rd32(tx.pkts[1] + 48u) == x1e_qrtr::kPortServloc);

    const char svcName[] = "tms/servreg";
    uint8_t qmiReq[64] = {};
    const uint32_t nameLen = static_cast<uint32_t>(sizeof(svcName));
    const uint32_t tlvTotal = 3u + nameLen;
    qmiReq[0] = QCOM_QMI_REQUEST;
    qmiReq[1] = 0x34u; qmiReq[2] = 0x12u;
    qmiReq[3] = 0x21u; qmiReq[4] = 0x00u;
    qmiReq[5] = static_cast<uint8_t>(tlvTotal & 0xFFu);
    qmiReq[6] = static_cast<uint8_t>(tlvTotal >> 8);
    qmiReq[7] = 0x01u;
    qmiReq[8] = static_cast<uint8_t>(nameLen & 0xFFu);
    qmiReq[9] = static_cast<uint8_t>(nameLen >> 8);
    memcpy(qmiReq + 10u, svcName, nameLen);
    const uint32_t qmiLen = 7u + tlvTotal;

    uint8_t dataFrame[128] = {};
    x1e_qrtr::wr32(dataFrame + 0u,  x1e_qrtr::kVersion1);
    x1e_qrtr::wr32(dataFrame + 4u,  x1e_qrtr::kTypeData);
    x1e_qrtr::wr32(dataFrame + 8u,  5u);
    x1e_qrtr::wr32(dataFrame + 12u, 77u);
    x1e_qrtr::wr32(dataFrame + 16u, 0u);
    x1e_qrtr::wr32(dataFrame + 20u, qmiLen);
    x1e_qrtr::wr32(dataFrame + 24u, 1u);
    x1e_qrtr::wr32(dataFrame + 28u, x1e_qrtr::kPortServloc);
    memcpy(dataFrame + 32u, qmiReq, qmiLen);

    assert(x1e_qrtr::receive(&st, dataFrame, 32u + ((qmiLen + 3u) & ~3u)) == 0);
    assert(st.servlocReqs == 1u && st.servlocReplies == 1u && st.servlocFailed == 0u);
    assert(tx.count == 3u);
    const uint8_t *rep = tx.pkts[2];
    const uint32_t repQmiLen = x1e_qrtr::rd32(rep + 20u);
    QcomQmiMessage qm{};
    assert(qcom_qmi_parse(rep + 32u, repQmiLen, &qm) == 0);
    assert(qm.type == QCOM_QMI_RESPONSE && qm.transaction == 0x1234u && qm.message == 0x21u);
    uint32_t listSz = 0u;
    const uint8_t *listTlv = qcom_qmi_tlv(&qm, 0x12u, &listSz);
    assert(listTlv != nullptr && listSz > 1u && listTlv[0] == 4u);
}

} // namespace

int main()
{
    testUnitStateMachine();
    testGlinkLateOpenE2E();
    testGlinkDeferredIntentNoHelloDrop();
    testServlocResponder();
    printf("test_qrtr_probe: PASS (state-machine + QcomGlink late-open & deferred-intent + SERVLOC E2E)\n");
    return 0;
}
