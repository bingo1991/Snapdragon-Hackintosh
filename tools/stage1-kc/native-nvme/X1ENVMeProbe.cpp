// Clean-room read-only NVMe probe for the Yoga Slim 7x (X1E80100), stage 2.1.
// Written from the NVMe Base Specification (register map, admin/IO command layouts); no Linux/Windows driver code.
//
// What it does, once, at IOKit start (matched on IOResources):
//   1. PCIe config through the segment-6 ECAM window (DSDT MCFG; stage 0.7 read the same addresses after ExitBootServices):
//      root port at 0x70000000, the SSD (bus 1, dev 0, fn 0) at 0x70100000. Print IDs and the command registers; make sure
//      memory space + bus master are on in both (UEFI may drop bus master at ExitBootServices).
//   2. BAR0 → NVMe registers. Reset the controller (CC.EN=0; UEFI's queues lived in boot-services memory, which is gone),
//      then bring it up with our own 16-entry admin queue, 4 KiB pages, no interrupts (completions are polled).
//   3. Identify Controller, Identify Namespace 1, create one IO CQ/SQ pair, READ LBA 1 (the GPT header) and print it.
// Only Identify, Create IO CQ/SQ and Read are ever issued: nothing is written to the disk.
//
// DMA: the live device tree on this model has no iommu-map on pcie@1bf8000 and marks it dma-coherent; Linux (EL1 under
// Gunyah, like XNU here) does NVMe DMA with plain physical addresses. Buffers are physically contiguous, below 2^48.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/OSByteOrder.h>
#include <mach/kmod.h>
#include <stdarg.h>

namespace {
constexpr uint64_t kEcamRootPort = 0x70000000ULL;   // segment 6, bus 0
constexpr uint64_t kEcamSSD = 0x70100000ULL;        // segment 6, bus 1, dev 0, fn 0
constexpr unsigned kAdminEntries = 16;
constexpr unsigned kIOEntries = 16;
constexpr uint16_t kIOQueueID = 1;

// controller registers (NVMe Base Spec, "Controller Registers")
constexpr uint32_t kCAP = 0x00, kVS = 0x08, kCC = 0x14, kCSTS = 0x1c, kAQA = 0x24, kASQ = 0x28, kACQ = 0x30;
constexpr uint32_t kCSTS_RDY = 1u, kCSTS_CFS = 2u;

struct SQE {   // 64-byte submission queue entry
    uint32_t cdw0;     // opcode | cid << 16
    uint32_t nsid;
    uint32_t cdw2, cdw3;
    uint64_t mptr;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};
static_assert(sizeof(SQE) == 64, "SQE");
struct CQE {   // 16-byte completion queue entry
    uint32_t dw0, dw1;
    uint16_t sqhd, sqid;
    uint16_t cid, status;   // status bit 0 = phase tag
};
static_assert(sizeof(CQE) == 16, "CQE");

struct DMA {
    IOBufferMemoryDescriptor *md = nullptr;
    void *va = nullptr;
    uint64_t pa = 0;
    bool alloc(IOByteCount size) {
        md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
            size, 0x0000FFFFFFFFF000ULL);
        if (!md) {
            return false;
        }
        va = md->getBytesNoCopy();
        IOByteCount len = 0;
        pa = md->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
        if (!va || !pa || len < size) {
            return false;
        }
        bzero(va, size);
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)va, size);
        return true;
    }
    void release() { if (md) { md->release(); md = nullptr; } }
};

struct Mapping {
    IOMemoryDescriptor *md = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    bool map_io(uint64_t pa, IOByteCount len) {
        md = IOMemoryDescriptor::withPhysicalAddress(pa, len, kIODirectionInOut);
        if (!md) {
            return false;
        }
        map = md->createMappingInTask(kernel_task, 0, (IOOptionBits)kIOMapAnywhere | (IOOptionBits)kIOMapInhibitCache);
        if (!map) {
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        return base != nullptr;
    }
    uint32_t r32(uint32_t off) const { return *reinterpret_cast<volatile uint32_t *>(base + off); }
    uint16_t r16(uint32_t off) const { return *reinterpret_cast<volatile uint16_t *>(base + off); }
    void w32(uint32_t off, uint32_t v) const { *reinterpret_cast<volatile uint32_t *>(base + off) = v; __builtin_arm_dsb(0xf); }
    void w16(uint32_t off, uint16_t v) const { *reinterpret_cast<volatile uint16_t *>(base + off) = v; __builtin_arm_dsb(0xf); }
    uint64_t r64(uint32_t off) const { return (uint64_t)r32(off) | ((uint64_t)r32(off + 4) << 32); }
    void w64(uint32_t off, uint64_t v) const { w32(off, (uint32_t)v); w32(off + 4, (uint32_t)(v >> 32)); }
    void release() {
        if (map) { map->release(); map = nullptr; }
        if (md) { md->release(); md = nullptr; }
        base = nullptr;
    }
};

struct Queue {
    DMA sq, cq;
    unsigned entries = 0, tail = 0, head = 0;
    uint16_t phase = 1, qid = 0, next_cid = 1;
};

void copy_trimmed(char *dst, const uint8_t *src, size_t n) {   // Identify strings: ASCII, space padded
    size_t len = n;
    while (len && (src[len - 1] == ' ' || src[len - 1] == 0)) {
        len--;
    }
    for (size_t i = 0; i < len; i++) {
        dst[i] = (src[i] >= 0x20 && src[i] < 0x7f) ? (char)src[i] : '?';
    }
    dst[len] = 0;
}
} // namespace

class X1ENVMeProbe : public IOService {
    OSDeclareDefaultStructors(X1ENVMeProbe)
public:
    bool start(IOService *provider) override;

private:
    Mapping bar_;
    uint32_t dstrd_ = 0;
    uint32_t timeout_ms_ = 0;
    Queue admin_, io_;
    IOWorkLoop *wl_ = nullptr;
    IOTimerEventSource *replay_timer_ = nullptr;
    char summary_[2048] = {};
    size_t summary_len_ = 0;

    void logf(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
    static void replaySummary(OSObject *owner, IOTimerEventSource *sender);
    bool wait_ready(bool ready);
    uint32_t doorbell(uint16_t qid, bool cq) const { return 0x1000u + (2u * qid + (cq ? 1u : 0u)) * (4u << dstrd_); }
    int submit(Queue &q, SQE cmd, uint32_t *dw0_out);
    void probe();
};

OSDefineMetaClassAndStructors(X1ENVMeProbe, IOService)

void
X1ENVMeProbe::logf(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    IOLog("%s", line);
    size_t copy = (size_t)n;
    if (copy >= sizeof(line)) {
        copy = sizeof(line) - 1;
    }
    if (summary_len_ + copy < sizeof(summary_) - 1) {
        memcpy(summary_ + summary_len_, line, copy);
        summary_len_ += copy;
        summary_[summary_len_] = 0;
    }
}

void
X1ENVMeProbe::replaySummary(OSObject *owner, IOTimerEventSource * /*sender*/)
{
    auto *self = OSDynamicCast(X1ENVMeProbe, owner);
    if (!self || self->summary_len_ == 0) {
        return;
    }
    IOLog("======== [STAGE 2.1 NVMe PROBE SUMMARY] ========\n");
    // Print line-by-line so IOLog does not truncate long buffers.
    char *p = self->summary_;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) {
            *nl = 0;
            IOLog("%s\n", p);
            *nl = '\n';
            p = nl + 1;
        } else {
            IOLog("%s\n", p);
            break;
        }
    }
    IOLog("================================================\n");
}

bool
X1ENVMeProbe::wait_ready(bool ready)
{
    for (uint32_t ms = 0; ms <= timeout_ms_; ms++) {
        const uint32_t csts = bar_.r32(kCSTS);
        if (csts == 0xffffffffu || (csts & kCSTS_CFS)) {
            logf("[x1e-nvme] CSTS=0x%08x (fatal) while waiting for RDY=%d\n", csts, ready);
            return false;
        }
        if (((csts & kCSTS_RDY) != 0) == ready) {
            return true;
        }
        IODelay(1000);
    }
    logf("[x1e-nvme] timeout (%u ms) waiting for RDY=%d, CSTS=0x%08x\n", timeout_ms_, ready, bar_.r32(kCSTS));
    return false;
}

// Submit one command and poll for its completion. Returns the 15-bit status (0 = success) or -1 on timeout.
int
X1ENVMeProbe::submit(Queue &q, SQE cmd, uint32_t *dw0_out)
{
    const uint16_t cid = q.next_cid++;
    cmd.cdw0 |= (uint32_t)cid << 16;
    SQE *sq = static_cast<SQE *>(q.sq.va);
    sq[q.tail] = cmd;
    IOFlushProcessorCache(kernel_task, (IOVirtualAddress)&sq[q.tail], sizeof(SQE));
    __builtin_arm_dsb(0xf);
    q.tail = (q.tail + 1) % q.entries;
    bar_.w32(doorbell(q.qid, false), q.tail);

    volatile CQE *cq = static_cast<volatile CQE *>(q.cq.va);
    for (uint32_t us = 0; us < 2000000; us += 10) {   // 2 s per command
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)&cq[q.head], sizeof(CQE));
        __builtin_arm_dsb(0xf);
        const uint16_t st = cq[q.head].status;
        if ((st & 1u) == q.phase) {
            const uint16_t got_cid = cq[q.head].cid;
            if (dw0_out) {
                *dw0_out = cq[q.head].dw0;
            }
            q.head = (q.head + 1) % q.entries;
            if (q.head == 0) {
                q.phase ^= 1;
            }
            bar_.w32(doorbell(q.qid, true), q.head);
            if (got_cid != cid) {
                logf("[x1e-nvme] completion cid %u != submitted %u\n", got_cid, cid);
            }
            return (st >> 1) & 0x7fff;
        }
        IODelay(10);
    }
    logf("[x1e-nvme] command opc 0x%02x qid %u timed out, CSTS=0x%08x\n", cmd.cdw0 & 0xff, q.qid, bar_.r32(kCSTS));
    return -1;
}

void
X1ENVMeProbe::probe()
{
    Mapping rp, ssd;
    DMA ident, data;

    if (!rp.map_io(kEcamRootPort, 0x1000) || !ssd.map_io(kEcamSSD, 0x1000)) {
        logf("[x1e-nvme] cannot map ECAM\n");
        goto out;
    }
    {
        const uint32_t rp_id = rp.r32(0), ssd_id = ssd.r32(0);
        const uint16_t rp_cmd = rp.r16(4), ssd_cmd = ssd.r16(4);
        logf("[x1e-nvme] ECAM rp=0x%08x(cmd=0x%04x) ssd=0x%08x(cmd=0x%04x) class=0x%06x\n",
            rp_id, rp_cmd, ssd_id, ssd_cmd, ssd.r32(8) >> 8);
        if (ssd_id == 0xffffffffu || ssd_id == 0) {
            logf("[x1e-nvme] no device behind the root port (link down?)\n");
            goto out;
        }
        if ((rp_cmd & 0x6) != 0x6) {
            rp.w16(4, rp_cmd | 0x6);   // memory space + bus master: the bridge must forward the SSD's DMA upstream
        }
        if ((ssd_cmd & 0x6) != 0x6) {
            ssd.w16(4, ssd_cmd | 0x6);
        }
        const uint64_t bar0 = ((uint64_t)ssd.r32(0x14) << 32) | (ssd.r32(0x10) & ~0xfULL);
        logf("[x1e-nvme] enabled: rp_cmd=0x%04x ssd_cmd=0x%04x BAR0=0x%llx\n", rp.r16(4), ssd.r16(4), bar0);
        if (!bar0 || !bar_.map_io(bar0, 0x2000)) {
            logf("[x1e-nvme] cannot map BAR0\n");
            goto out;
        }
    }
    {
        const uint64_t cap = bar_.r64(kCAP);
        const uint32_t vs = bar_.r32(kVS);
        dstrd_ = (uint32_t)((cap >> 32) & 0xf);
        timeout_ms_ = (uint32_t)((cap >> 24) & 0xff) * 500u;
        if (timeout_ms_ == 0) {
            timeout_ms_ = 500;
        }
        const unsigned mqes = (unsigned)(cap & 0xffff) + 1, mpsmin = (unsigned)((cap >> 48) & 0xf);
        logf("[x1e-nvme] CAP=0x%016llx (MQES %u DSTRD %u TO %u ms MPSMIN %u) VS=%u.%u\n",
            cap, mqes, dstrd_, timeout_ms_, mpsmin, vs >> 16, (vs >> 8) & 0xff);
        if (mpsmin != 0 || mqes < kIOEntries) {
            logf("[x1e-nvme] controller does not take 4 KiB pages / %u-entry queues\n", kIOEntries);
            goto out;
        }
    }
    if (!admin_.sq.alloc(4096) || !admin_.cq.alloc(4096) || !io_.sq.alloc(4096) || !io_.cq.alloc(4096) ||
        !ident.alloc(4096) || !data.alloc(4096)) {
        logf("[x1e-nvme] cannot allocate DMA buffers\n");
        goto out;
    }
    IOLog("[x1e-nvme] DMA: ASQ 0x%llx ACQ 0x%llx data 0x%llx\n", admin_.sq.pa, admin_.cq.pa, data.pa);

    // reset, then enable with our admin queue
    bar_.w32(kCC, bar_.r32(kCC) & ~1u);
    if (!wait_ready(false)) {
        goto out;
    }
    admin_.entries = kAdminEntries;
    bar_.w32(kAQA, ((kAdminEntries - 1) << 16) | (kAdminEntries - 1));
    bar_.w64(kASQ, admin_.sq.pa);
    bar_.w64(kACQ, admin_.cq.pa);
    bar_.w32(kCC, (4u << 20) | (6u << 16) | 1u);   // IOCQES 16 B, IOSQES 64 B, MPS 4 KiB, NVM command set, EN
    if (!wait_ready(true)) {
        goto out;
    }
    IOLog("[x1e-nvme] controller enabled with our admin queue, CC=0x%08x CSTS=0x%08x\n", bar_.r32(kCC), bar_.r32(kCSTS));

    {
        SQE c = {};
        c.cdw0 = 0x06;   // Identify
        c.prp1 = ident.pa;
        c.cdw10 = 1;     // CNS 1: controller
        int st = submit(admin_, c, nullptr);
        if (st != 0) {
            logf("[x1e-nvme] Identify Controller failed, status 0x%x\n", st);
            goto out;
        }
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)ident.va, 4096);
        __builtin_arm_dsb(0xf);
        const uint8_t *id = static_cast<const uint8_t *>(ident.va);
        char sn[21], mn[41], fr[9];
        copy_trimmed(sn, id + 4, 20);
        copy_trimmed(mn, id + 24, 40);
        copy_trimmed(fr, id + 64, 8);
        logf("[x1e-nvme] Ctrl: VID 0x%04x \"%s\" fw \"%s\" NN %u\n",
            OSReadLittleInt16(id, 0), mn, fr, OSReadLittleInt32(id, 516));
    }
    uint32_t lba_bytes;
    {
        SQE c = {};
        c.cdw0 = 0x06;
        c.nsid = 1;
        c.prp1 = ident.pa;
        c.cdw10 = 0;     // CNS 0: namespace
        bzero(ident.va, 4096);
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)ident.va, 4096);
        int st = submit(admin_, c, nullptr);
        if (st != 0) {
            logf("[x1e-nvme] Identify Namespace 1 failed, status 0x%x\n", st);
            goto out;
        }
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)ident.va, 4096);
        __builtin_arm_dsb(0xf);
        const uint8_t *ns = static_cast<const uint8_t *>(ident.va);
        const uint64_t nsze = OSReadLittleInt64(ns, 0);
        const unsigned flbas = ns[26] & 0xf;
        const unsigned lbads = ns[128 + 4 * flbas + 2];
        lba_bytes = 1u << lbads;
        logf("[x1e-nvme] NS1: %llu LBAs x %u B = %llu MiB\n", nsze, lba_bytes, (nsze * lba_bytes) >> 20);
        if (lba_bytes < 512 || lba_bytes > 4096) {
            logf("[x1e-nvme] unexpected LBA size\n");
            goto out;
        }
    }
    {
        io_.entries = kIOEntries;
        io_.qid = kIOQueueID;
        SQE c = {};
        c.cdw0 = 0x05;   // Create IO Completion Queue
        c.prp1 = io_.cq.pa;
        c.cdw10 = ((kIOEntries - 1) << 16) | kIOQueueID;
        c.cdw11 = 1;     // physically contiguous, interrupts off
        int st = submit(admin_, c, nullptr);
        if (st == 0) {
            c = {};
            c.cdw0 = 0x01;   // Create IO Submission Queue
            c.prp1 = io_.sq.pa;
            c.cdw10 = ((kIOEntries - 1) << 16) | kIOQueueID;
            c.cdw11 = ((uint32_t)kIOQueueID << 16) | 1;
            st = submit(admin_, c, nullptr);
        }
        if (st != 0) {
            logf("[x1e-nvme] creating IO queue pair failed, status 0x%x\n", st);
            goto out;
        }
    }
    {
        SQE c = {};
        c.cdw0 = 0x02;   // Read
        c.nsid = 1;
        c.prp1 = data.pa;
        c.cdw10 = 1;     // SLBA 1: the GPT header
        c.cdw11 = 0;
        c.cdw12 = 0;     // one LBA
        int st = submit(io_, c, nullptr);
        if (st != 0) {
            logf("[x1e-nvme] READ LBA 1 failed, status 0x%x\n", st);
            goto out;
        }
        IOFlushProcessorCache(kernel_task, (IOVirtualAddress)data.va, 4096);
        __builtin_arm_dsb(0xf);
        const uint8_t *g = static_cast<const uint8_t *>(data.va);
        char sig[9];
        for (int i = 0; i < 8; i++) {
            sig[i] = (g[i] >= 0x20 && g[i] < 0x7f) ? (char)g[i] : '.';
        }
        sig[8] = 0;
        const uint64_t part_lba = OSReadLittleInt64(g, 72);
        const uint32_t entry_sz = OSReadLittleInt32(g, 84);
        logf("[x1e-nvme] LBA 1 GPT: \"%s\" rev 0x%08x usable %llu..%llu entries %u x %uB @LBA %llu\n",
            sig, OSReadLittleInt32(g, 8), OSReadLittleInt64(g, 40), OSReadLittleInt64(g, 48),
            OSReadLittleInt32(g, 80), entry_sz, part_lba);

        // Also read first 2 LBAs of GPT partition entries (up to 8 entries on 512B LBA) to cross-check partition table
        if (sig[0] == 'E' && sig[1] == 'F' && sig[2] == 'I' && entry_sz == 128 && part_lba >= 2) {
            bzero(data.va, 4096);
            IOFlushProcessorCache(kernel_task, (IOVirtualAddress)data.va, 4096);
            SQE p = {};
            p.cdw0 = 0x02;
            p.nsid = 1;
            p.prp1 = data.pa;
            p.cdw10 = (uint32_t)part_lba;
            p.cdw11 = (uint32_t)(part_lba >> 32);
            p.cdw12 = (lba_bytes == 512) ? 1 : 0;   // 2 x 512B = 1024B (8 entries) or 1 x 4096B
            if (submit(io_, p, nullptr) == 0) {
                IOFlushProcessorCache(kernel_task, (IOVirtualAddress)data.va, 4096);
                __builtin_arm_dsb(0xf);
                const uint8_t *pe = static_cast<const uint8_t *>(data.va);
                for (unsigned i = 0; i < 6; i++) {
                    const uint8_t *e = pe + i * 128;
                    const uint64_t first = OSReadLittleInt64(e, 32);
                    const uint64_t last = OSReadLittleInt64(e, 40);
                    if (first == 0 && last == 0) {
                        continue;
                    }
                    logf("[x1e-nvme] GPT p%u: LBA %llu..%llu (%llu MiB)\n",
                        i + 1, first, last, ((last - first + 1) * lba_bytes) >> 20);
                }
            }
        }
        logf("[x1e-nvme] STAGE 2.1 %s: NVMe adopted after ExitBootServices, polled IO read works\n",
            (sig[0] == 'E' && sig[1] == 'F' && sig[2] == 'I') ? "PASS" : "READ-OK-BUT-NO-GPT");
    }
out:
    data.release();
    ident.release();
    ssd.release();
    rp.release();
    // the controller is left enabled with our queues; nothing else uses it in this build
}

bool
X1ENVMeProbe::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }
    IOLog("[x1e-nvme] X1ENVMeProbe starting (read-only)\n");
    probe();
    wl_ = IOWorkLoop::workLoop();
    if (wl_) {
        replay_timer_ = IOTimerEventSource::timerEventSource(this, &X1ENVMeProbe::replaySummary);
        if (replay_timer_ && wl_->addEventSource(replay_timer_) == kIOReturnSuccess) {
            replay_timer_->setTimeoutMS(10000);
        }
    }
    return true;
}

extern "C" {
kern_return_t x1e_nvme_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t x1e_nvme_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
}
