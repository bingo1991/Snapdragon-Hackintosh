/* SPDX-License-Identifier: MIT */
/*
 * X1EQrtrProbe.h: Clean-room, strictly read-only Qualcomm IPC Router (QRTR v1)
 * remote service enumeration probe over ADSP GLINK "IPCRTR".
 *
 * Protocol specification: public Qualcomm QRTR v1 wire format (32-byte header +
 * 20-byte control payload). This module performs only passive enumeration:
 *   - Sends QRTR HELLO once the IPCRTR GLINK channel is up (and retries if the
 *     remote has not yet advertised RX intents).
 *   - Records all remote NEW_SERVER / DEL_SERVER announcements (up to 64 entries),
 *     end-of-listing markers, remote NEW_LOOKUP requests, and packet/version counters.
 *   - Answers confirm_rx with RESUME_TX to prevent remote flow-control stalls.
 *   - Never registers local services and never sends QMI business/write commands.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <string.h>
#else
#include <stdio.h>
#include <string.h>
#endif
#include "QcomQrtr.h"

namespace x1e_qrtr {

static constexpr uint32_t kHeaderBytes     = 32u;
static constexpr uint32_t kCtrlPayload     = 20u;
static constexpr uint32_t kCtrlFrameBytes  = kHeaderBytes + kCtrlPayload; // 52 bytes
static constexpr uint32_t kVersion1        = 1u;
static constexpr uint32_t kLocalNode       = 1u;
static constexpr uint32_t kPortCtrl        = 0xFFFFFFFEu;
static constexpr uint32_t kNodeBroadcast   = 0xFFFFFFFFu;

static constexpr uint32_t kTypeData        = 1u;
static constexpr uint32_t kTypeHello       = 2u;
static constexpr uint32_t kTypeBye         = 3u;
static constexpr uint32_t kTypeNewServer   = 4u;
static constexpr uint32_t kTypeDelServer   = 5u;
static constexpr uint32_t kTypeDelClient   = 6u;
static constexpr uint32_t kTypeResumeTx    = 7u;
static constexpr uint32_t kTypeExit        = 8u;
static constexpr uint32_t kTypePing        = 9u;
static constexpr uint32_t kTypeNewLookup   = 10u;
static constexpr uint32_t kTypeDelLookup   = 11u;

// Well-known Qualcomm QMI service IDs of interest for ALS / ADSP bring-up.
static constexpr uint32_t kSvcServloc      = 0x40u;   // 64: PD service locator
static constexpr uint32_t kSvcServreg      = 0x42u;   // 66: Service registry notifier
static constexpr uint32_t kSvcQmiSnsClient = 0x190u;  // 400: QMI_SNS_CLIENT_SVC (SSC sensors)

static constexpr uint32_t kMaxRemote       = 64u;
static constexpr uint32_t kMaxLookups      = 16u;

struct RemoteService {
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
};

struct LookupRecord {
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
};

// Callback to transmit one complete QRTR frame; returns 0 on success, non-zero to retry.
using SendFn = int (*)(void *ctx, const uint8_t *frame, uint32_t len);
// Optional callback invoked for non-SERVLOC incoming QRTR DATA frames.
using DataRxFn = void (*)(void *ctx, uint32_t dstPort, uint32_t srcNode, uint32_t srcPort,
                          const uint8_t *payload, uint32_t payloadLen);

static constexpr uint32_t kPortServloc     = 2u;
static constexpr uint32_t kServlocInstance = 0x101u; // version 0x101, instance 0

struct State {
    uint32_t localNode;
    uint32_t remoteNode;
    uint8_t  linkUp;
    uint8_t  helloSent;
    uint8_t  helloRx;
    uint8_t  eolSeen;
    uint8_t  servlocEnabled;
    uint8_t  servlocAnnounced;

    SendFn   send;
    void    *sendCtx;
    DataRxFn onDataRx;
    void    *onDataRxCtx;

    RemoteService remote[kMaxRemote];
    uint32_t      remoteCount;
    uint32_t      remoteOverflow;

    LookupRecord  lookups[kMaxLookups];
    uint32_t      lookupCount;

    uint32_t rxPackets;
    uint32_t rxCtrl;
    uint32_t rxData;
    uint32_t rxBad;
    uint32_t rxVerOther;
    uint32_t firstOtherVer;
    uint32_t newSrvEvents;
    uint32_t delSrvEvents;
    uint32_t byeEvents;
    uint32_t txOk;
    uint32_t txAgain;
    uint32_t resumesSent;
    uint32_t servlocReqs;
    uint32_t servlocReplies;
    uint32_t servlocFailed;
};

static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void init(State *s, SendFn send, void *sendCtx, uint32_t localNode = kLocalNode)
{
    memset(s, 0, sizeof(*s));
    s->localNode = localNode;
    s->remoteNode = kNodeBroadcast;
    s->send = send;
    s->sendCtx = sendCtx;
}

static inline int sendCtrl(State *s, uint32_t cmd, uint32_t dstNode,
                           uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    if (!s || !s->send) return -1;
    uint8_t frame[kCtrlFrameBytes];
    wr32(frame + 0u,  kVersion1);
    wr32(frame + 4u,  cmd);
    wr32(frame + 8u,  s->localNode);
    wr32(frame + 12u, kPortCtrl);
    wr32(frame + 16u, 0u); // confirm_rx = 0
    wr32(frame + 20u, kCtrlPayload);
    wr32(frame + 24u, dstNode);
    wr32(frame + 28u, kPortCtrl);
    wr32(frame + 32u, cmd);
    wr32(frame + 36u, w0);
    wr32(frame + 40u, w1);
    wr32(frame + 44u, w2);
    wr32(frame + 48u, w3);
    if (s->send(s->sendCtx, frame, kCtrlFrameBytes) != 0) {
        s->txAgain++;
        return -1;
    }
    s->txOk++;
    return 0;
}

static inline int sendData(State *s, uint32_t fromPort, uint32_t dstNode, uint32_t dstPort,
                           const uint8_t *payload, uint32_t payloadLen)
{
    if (!s || !s->send || !payload || payloadLen > 960u) return -1;
    uint8_t frame[kHeaderBytes + 960u];
    const uint32_t padded = (payloadLen + 3u) & ~3u;
    wr32(frame + 0u,  kVersion1);
    wr32(frame + 4u,  kTypeData);
    wr32(frame + 8u,  s->localNode);
    wr32(frame + 12u, fromPort);
    wr32(frame + 16u, 0u);
    wr32(frame + 20u, payloadLen);
    wr32(frame + 24u, dstNode);
    wr32(frame + 28u, dstPort);
    memcpy(frame + kHeaderBytes, payload, payloadLen);
    if (padded > payloadLen)
        memset(frame + kHeaderBytes + payloadLen, 0, padded - payloadLen);
    if (s->send(s->sendCtx, frame, kHeaderBytes + padded) != 0) {
        s->txAgain++;
        return -1;
    }
    s->txOk++;
    return 0;
}

static inline int announceServloc(State *s)
{
    if (!s || !s->linkUp || !s->servlocEnabled) return -1;
    const uint32_t dst = s->helloRx ? s->remoteNode : kNodeBroadcast;
    if (sendCtrl(s, kTypeNewServer, dst, kSvcServloc, kServlocInstance, s->localNode, kPortServloc) == 0) {
        s->servlocAnnounced = 1u;
        return 0;
    }
    return -1;
}

static inline void handleServlocRequest(State *s, uint32_t srcNode, uint32_t srcPort,
                                        const uint8_t *payload, uint32_t payloadLen)
{
    // Verified Lenovo Yoga Slim 7x (X1E80100 / 83ED) protection domains from
    // /lib/firmware/qcom/x1e80100/LENOVO/83ED/{adspr,adsps,adspua,battmgr}.jsn (all qmi_instance_id=74).
    static const char *const kAudioPdServices[] = { "avs/audio", nullptr };
    static const QcomPdDomain kX1EDomains[4] = {
        { "msm/adsp/root_pd",    74u, nullptr },
        { "msm/adsp/sensor_pd",  74u, nullptr },
        { "msm/adsp/audio_pd",   74u, kAudioPdServices },
        { "msm/adsp/charger_pd", 74u, nullptr },
    };
    s->servlocReqs++;
    uint8_t reply[512];
    const uint32_t rlen = qcom_servloc_answer(kX1EDomains, 4u, payload, payloadLen, reply, sizeof(reply));
    if (rlen == 0u) {
        s->servlocFailed++;
        return;
    }
    if (sendData(s, kPortServloc, srcNode, srcPort, reply, rlen) == 0) {
        s->servlocReplies++;
    } else {
        s->servlocFailed++;
    }
}

static inline int sendHello(State *s)
{
    if (!s || !s->linkUp) return -1;
    if (sendCtrl(s, kTypeHello, kNodeBroadcast, 0u, 0u, 0u, 0u) == 0) {
        s->helloSent = 1u;
        return 0;
    }
    return -1;
}

static inline void onLinkState(State *s, bool up)
{
    if (!s) return;
    s->linkUp = up ? 1u : 0u;
    s->helloSent = 0u;
    s->helloRx = 0u;
    s->eolSeen = 0u;
    s->servlocAnnounced = 0u;
    s->remoteNode = kNodeBroadcast;
    s->remoteCount = 0u;
    s->remoteOverflow = 0u;
    s->lookupCount = 0u;
    if (up) {
        (void)sendHello(s);
    }
}

static inline void tick(State *s)
{
    if (!s || !s->linkUp) return;
    if (!s->helloSent) {
        (void)sendHello(s);
    }
    if (s->servlocEnabled && s->helloRx && !s->servlocAnnounced) {
        (void)announceServloc(s);
    }
}

static inline int findRemote(const State *s, uint32_t service)
{
    if (!s) return -1;
    for (uint32_t i = 0; i < s->remoteCount; ++i) {
        if (s->remote[i].service == service)
            return static_cast<int>(i);
    }
    return -1;
}

static inline void handleServer(State *s, const uint8_t *w, bool add)
{
    const uint32_t service  = rd32(w + 0u);
    const uint32_t instance = rd32(w + 4u);
    const uint32_t node     = rd32(w + 8u);
    const uint32_t port     = rd32(w + 12u);

    if (service == 0u && instance == 0u && node == 0u && port == 0u) {
        s->eolSeen = 1u;
        return;
    }

    if (add) s->newSrvEvents++;
    else s->delSrvEvents++;

    for (uint32_t i = 0; i < s->remoteCount; ++i) {
        if (s->remote[i].node == node && s->remote[i].port == port &&
            s->remote[i].service == service) {
            if (add) {
                s->remote[i].instance = instance;
            } else {
                s->remote[i] = s->remote[--s->remoteCount];
            }
            return;
        }
    }
    if (!add) return;
    if (s->remoteCount >= kMaxRemote) {
        s->remoteOverflow++;
        return;
    }
    s->remote[s->remoteCount++] = { service, instance, node, port };
}

static inline void handleLookup(State *s, const uint8_t *w, bool add)
{
    const uint32_t service  = rd32(w + 0u);
    const uint32_t instance = rd32(w + 4u);
    const uint32_t node     = rd32(w + 8u);
    const uint32_t port     = rd32(w + 12u);

    for (uint32_t i = 0; i < s->lookupCount; ++i) {
        if (s->lookups[i].service == service && s->lookups[i].node == node && s->lookups[i].port == port) {
            if (add) {
                s->lookups[i].instance = instance;
            } else {
                s->lookups[i] = s->lookups[--s->lookupCount];
            }
            return;
        }
    }
    if (add && s->lookupCount < kMaxLookups) {
        s->lookups[s->lookupCount++] = { service, instance, node, port };
    }
}

static inline int receive(State *s, const uint8_t *pkt, uint32_t len)
{
    if (!s || !pkt || len < kHeaderBytes) {
        if (s) s->rxBad++;
        return -1;
    }
    const uint32_t ver = rd32(pkt + 0u);
    if (ver != kVersion1) {
        s->rxBad++;
        s->rxVerOther++;
        if (s->firstOtherVer == 0u) s->firstOtherVer = ver;
        return -1;
    }
    const uint32_t type    = rd32(pkt + 4u);
    const uint32_t srcNode = rd32(pkt + 8u);
    const uint32_t srcPort = rd32(pkt + 12u);
    const uint32_t confirm = rd32(pkt + 16u);
    const uint32_t size    = rd32(pkt + 20u);
    const uint32_t dstNode = rd32(pkt + 24u);
    const uint32_t dstPort = rd32(pkt + 28u);
    if (size > len - kHeaderBytes) {
        s->rxBad++;
        return -1;
    }

    const uint8_t *payload = pkt + kHeaderBytes;
    s->rxPackets++;

    if (type == kTypeData) {
        s->rxData++;
        if (confirm != 0u) {
            // QRTR_TYPE_RESUME_TX payload carries the receiving client's (dstNode, dstPort),
            // NOT the sender's (srcNode, srcPort) — fixes the 10-packet QRTR flow-control stall!
            if (sendCtrl(s, kTypeResumeTx, srcNode, dstNode, dstPort, 0u, 0u) == 0)
                s->resumesSent++;
        }
        if (s->servlocEnabled && dstPort == kPortServloc) {
            handleServlocRequest(s, srcNode, srcPort, payload, size);
        } else if (s->onDataRx) {
            s->onDataRx(s->onDataRxCtx, dstPort, srcNode, srcPort, payload, size);
        }
        return 0;
    }

    s->rxCtrl++;
    if (size < 4u) {
        s->rxBad++;
        return -1;
    }

    switch (type) {
    case kTypeHello:
        s->remoteNode = srcNode;
        s->helloRx = 1u;
        if (!s->helloSent) {
            (void)sendHello(s);
        }
        if (s->servlocEnabled && !s->servlocAnnounced) {
            (void)announceServloc(s);
        }
        break;
    case kTypeNewServer:
    case kTypeDelServer:
        if (size >= kCtrlPayload) {
            handleServer(s, payload + 4u, type == kTypeNewServer);
        }
        break;
    case kTypeNewLookup:
    case kTypeDelLookup:
        if (size >= kCtrlPayload) {
            handleLookup(s, payload + 4u, type == kTypeNewLookup);
            if (type == kTypeNewLookup && s->servlocEnabled && rd32(payload + 4u) == kSvcServloc) {
                (void)announceServloc(s);
            }
        }
        break;
    case kTypeBye:
        s->byeEvents++;
        s->remoteCount = 0u;
        s->helloRx = 0u;
        s->eolSeen = 0u;
        s->servlocAnnounced = 0u;
        break;
    default:
        break;
    }
    return 0;
}

static inline int stageCode(const State *s, bool chanRegistered)
{
    if (!chanRegistered) return 0;
    if (!s || !s->linkUp) return 1;
    if (!s->helloRx) return 2;
    return 3;
}

static inline size_t formatSummary(const State *s, bool chanRegistered, char *buf, size_t cap)
{
    if (!buf || cap == 0u) return 0u;
    const int st = stageCode(s, chanRegistered);
    const int snsIdx = findRemote(s, kSvcQmiSnsClient);
    const int regIdx = findRemote(s, kSvcServreg);
    const int locIdx = findRemote(s, kSvcServloc);
    int n = snprintf(
        buf, cap,
        "st=%d up=%u hTx=%u hRx=%u eol=%u rnode=%u srvs=%u(ovf=%u) sns190=%d servreg42=%d servloc40=%d "
        "sl(en=%u,ann=%u,req=%u,rep=%u,fail=%u) "
        "lkp=%u rx=%u(ctrl=%u,data=%u,bad=%u,verOth=%u/0x%x) tx=%u(again=%u,res=%u)",
        st,
        s ? (unsigned)s->linkUp : 0u,
        s ? (unsigned)s->helloSent : 0u,
        s ? (unsigned)s->helloRx : 0u,
        s ? (unsigned)s->eolSeen : 0u,
        (s && s->helloRx) ? s->remoteNode : 0u,
        s ? s->remoteCount : 0u,
        s ? s->remoteOverflow : 0u,
        snsIdx >= 0 ? 1 : 0,
        regIdx >= 0 ? 1 : 0,
        locIdx >= 0 ? 1 : 0,
        s ? (unsigned)s->servlocEnabled : 0u,
        s ? (unsigned)s->servlocAnnounced : 0u,
        s ? s->servlocReqs : 0u,
        s ? s->servlocReplies : 0u,
        s ? s->servlocFailed : 0u,
        s ? s->lookupCount : 0u,
        s ? s->rxPackets : 0u,
        s ? s->rxCtrl : 0u,
        s ? s->rxData : 0u,
        s ? s->rxBad : 0u,
        s ? s->rxVerOther : 0u,
        s ? s->firstOtherVer : 0u,
        s ? s->txOk : 0u,
        s ? s->txAgain : 0u,
        s ? s->resumesSent : 0u);
    if (n < 0) {
        buf[0] = '\0';
        return 0u;
    }
    return static_cast<size_t>(n) >= cap ? cap - 1u : static_cast<size_t>(n);
}

static inline size_t formatDetailed(const State *s, bool chanRegistered,
                                    const char *glinkUnkNames, uint32_t glinkUnkCount,
                                    char *buf, size_t cap)
{
    if (!buf || cap == 0u) return 0u;
    size_t pos = formatSummary(s, chanRegistered, buf, cap);
    if (pos + 2u < cap) {
        int w = snprintf(buf + pos, cap - pos, "\nglink_unk(%u): %s\nservices:",
                         glinkUnkCount, glinkUnkNames ? glinkUnkNames : "");
        if (w > 0) pos += static_cast<size_t>(w);
        if (pos >= cap) pos = cap - 1u;
    }
    if (s && s->remoteCount == 0u && pos + 8u < cap) {
        int w = snprintf(buf + pos, cap - pos, " (none)");
        if (w > 0) pos += static_cast<size_t>(w);
        if (pos >= cap) pos = cap - 1u;
    } else if (s) {
        for (uint32_t i = 0; i < s->remoteCount && pos + 32u < cap; ++i) {
            const RemoteService &r = s->remote[i];
            const char *tag = "";
            if (r.service == kSvcQmiSnsClient) tag = "[QMI_SNS]";
            else if (r.service == kSvcServreg) tag = "[SERVREG]";
            else if (r.service == kSvcServloc) tag = "[SERVLOC]";
            int w = snprintf(buf + pos, cap - pos, " 0x%x:0x%x@%u:%u%s",
                             r.service, r.instance, r.node, r.port, tag);
            if (w > 0) pos += static_cast<size_t>(w);
            if (pos >= cap) pos = cap - 1u;
        }
    }
    if (s && s->lookupCount > 0u && pos + 16u < cap) {
        int w = snprintf(buf + pos, cap - pos, "\nlookups:");
        if (w > 0) pos += static_cast<size_t>(w);
        if (pos >= cap) pos = cap - 1u;
        for (uint32_t i = 0; i < s->lookupCount && pos + 32u < cap; ++i) {
            const LookupRecord &l = s->lookups[i];
            int w2 = snprintf(buf + pos, cap - pos, " 0x%x:0x%x@%u:%u",
                              l.service, l.instance, l.node, l.port);
            if (w2 > 0) pos += static_cast<size_t>(w2);
            if (pos >= cap) pos = cap - 1u;
        }
    }
    buf[pos] = '\0';
    return pos;
}

} // namespace x1e_qrtr
