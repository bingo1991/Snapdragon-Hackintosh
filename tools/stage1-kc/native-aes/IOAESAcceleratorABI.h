// Clean-room ABI declaration for IOCryptoAcceleratorFamily::IOAESAccelerator (macOS 26/27 arm64e)
// Derived from public IOKit class hierarchy and vtable layout requirements (285 slots).
#pragma once

#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>

class IOCryptoAccelerator : public IOService {
    OSDeclareDefaultStructors(IOCryptoAccelerator)
public:
    virtual const char *getAlgorithmName();
};

struct IOAESIV {
    uint8_t bytes[16];
};

struct IOAESKeyData {
    uint32_t bits;
    uint8_t bytes[32];
    uint32_t selector;
};

enum IOAESOperation : uint32_t {
    kX1EAESEncrypt = 0,
    kX1EAESDecrypt = 1,
};

class IOAESAcceleratorCommand;
using IOAESCompletion = void (*)(void *refcon, int status);

class IOAESAccelerator : public IOCryptoAccelerator {
    OSDeclareDefaultStructors(IOAESAccelerator)
    uint8_t reservedFields_[0x98];

public:
    bool start(IOService *provider) override;
    IOWorkLoop *getWorkLoop() const override;
    IOReturn callPlatformFunction(const OSSymbol *sym, bool waitForFunction,
                                  void *p1, void *p2, void *p3, void *p4) override;
    const char *getAlgorithmName() override;

    virtual IOReturn performAES(void *srcAddr, void *dstAddr, task_t task,
                                uint64_t byteCount, IOAESIV *iv,
                                IOAESOperation op, IOAESKeyData *key,
                                IOAESCompletion completion, void *refcon);
    virtual IOReturn performAES(IOMemoryDescriptor *srcDesc, IOMemoryDescriptor *dstDesc,
                                uint64_t byteCount, IOAESIV *iv,
                                IOAESOperation op, IOAESKeyData *key,
                                uint64_t srcOffset, uint64_t dstOffset,
                                IOAESCompletion completion, void *refcon);
    virtual bool isKeySupported(unsigned selector);
    virtual unsigned getSupportedOptions();
    virtual IOReturn performAESQuantum(IOAESAcceleratorCommand *cmd);
    virtual void completeAESQuantum(IOAESAcceleratorCommand *cmd);
    virtual IOReturn performImmediateAES(IOAESAcceleratorCommand *cmd);
    virtual void disableHardwareKey(unsigned selector);
    virtual void createSpecialKeys();
    virtual IOReturn _queueLocked(IOAESAcceleratorCommand *cmd);
    virtual void _startCommand();
    virtual void _completeAES(IOAESAcceleratorCommand *cmd);
};

static_assert(sizeof(IOService) == 0x88, "Unexpected IOService size");
static_assert(sizeof(IOAESAccelerator) == 0x120, "Unexpected IOAESAccelerator size");
static_assert(sizeof(IOAESIV) == 16, "Unexpected IOAESIV size");
static_assert(__builtin_offsetof(IOAESKeyData, selector) == 36, "Unexpected IOAESKeyData layout");
