#include "X1EAudioPeriods.h"
#include "X1ESoundWireDout.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace x1e_audio;

static void checkDout()
{
    SoundWireTrial trial{};
    uint32_t registers[2][0x1500 / 4]{};
    uint32_t original[2][0x1500 / 4]{};
    constexpr uint32_t ports[] = {0x1124, 0x1164, 0x1424, 0x1464};
    for (uint32_t master = 0; master < 2; ++master) {
        for (uint32_t word = 0; word < 0x1500 / 4; ++word)
            registers[master][word] = master * 0x10000 + word;
        for (uint32_t bank = 0; bank < 4; ++bank) {
            const uint32_t index = ports[bank] / 4;
            registers[master][index] = bank < 2 ? 0xff010007 : 0xff020007;
            registers[master][index + 1] = 1;
        }
    }
    registers[0][0x1128 / 4] = 3;
    registers[0][0x1134 / 4] = 0;
    memcpy(original, registers, sizeof(original));
    auto read = [&](uint32_t master, uint32_t offset) {
        return registers[master][offset / 4];
    };
    bool fail = false;
    auto write = [&](uint32_t master, uint32_t offset, uint32_t value) {
        for (uint32_t port : ports)
            assert(offset != port + 16);
        if (fail && master == 1 && offset == 0x1464 && value == 0x01ff0207)
            return;
        registers[master][offset / 4] = value;
    };
    assert(trial.program(false, read, write));
    for (uint32_t master = 0; master < 2; ++master) {
        for (uint32_t port : ports) {
            assert(read(master, port) == (port < 0x1400 ? 0x01ff0107 : 0x01ff0207));
            assert(read(master, port + 4) == (!master && port == 0x1124 ? 3u : 0u));
            assert(read(master, port + 16) == original[master][(port + 16) / 4]);
            assert(!read(master, port + 20));
        }
    }
    assert(trial.program(true, read, write));
    assert(!memcmp(registers, original, sizeof(original)));
    fail = true;
    assert(!trial.program(false, read, write));
    assert(trial.failure.master == 1 && trial.failure.offset == 0x1464);
    assert(trial.failure.expected == 0x01ff0207 && trial.failure.actual == 0x00020007);
    assert(trial.program(true, read, write));
    assert(trial.failure.offset == 0x1464);
    assert(!memcmp(registers, original, sizeof(original)));
}

static void checkAsusSingleMaster()
{
    SoundWireTrial trial{};
    uint32_t registers[2][0x1500 / 4]{};
    uint32_t original[2][0x1500 / 4]{};
    constexpr uint32_t ports[] = {0x1124, 0x1164, 0x1424, 0x1464};
    for (uint32_t master = 0; master < 2; ++master) {
        for (uint32_t word = 0; word < 0x1500 / 4; ++word)
            registers[master][word] = master * 0x10000 + word;
        for (uint32_t bank = 0; bank < 4; ++bank) {
            const uint32_t index = ports[bank] / 4;
            registers[master][index] = bank < 2 ? 0xff010007 : 0xff020007;
            registers[master][index + 1] = 1;
        }
    }
    registers[0][0x1128 / 4] = 3;
    registers[0][0x1134 / 4] = 0;
    memcpy(original, registers, sizeof(original));

    uint32_t reads[2] = {}, writes[2] = {};
    auto read = [&](uint32_t master, uint32_t offset) {
        reads[master]++;
        return registers[master][offset / 4];
    };
    auto write = [&](uint32_t master, uint32_t offset, uint32_t value) {
        writes[master]++;
        registers[master][offset / 4] = value;
    };

    assert(trial.program(false, read, write, 1u));
    assert(writes[1] == 0u);
    assert(trial.program(true, read, write, 1u));
    assert(writes[1] == 0u);
    assert(!memcmp(registers, original, sizeof(original)));
    assert(!trial.program(false, read, write, 0u));
    assert(!trial.program(false, read, write, 3u));
}

int main()
{
    checkDout();
    checkAsusSingleMaster();
    AudioProbes probes;
    assert(probes.demand(10, 3, 0) == 3);
    assert(probes.demand(410, 0, 0) == 2);
    assert(probes.demand(610, 0, 1) == 1);
    assert(probes.demand(620, 1, 2) == 3);
    assert(probes.demand(630, 7, 3) == 0);
    assert(probes.demand(631, 0, 0) == 0);
    AudioPeriods<8> output{}, input{};
    for (uint32_t period = 0; period < 1000; ++period) {
        assert(output.available(period) && input.available(period));
        output.submit(period);
        input.submit(period);
        assert(!output.available(period + 8));
        assert(!input.finish(period + 8));
        if (period >= 3) {
            assert(input.finish(period - 3));
            assert(output.finish(period - 3));
            assert(!output.finish(period - 3));
            assert(input.count == 3 && output.count == 3);
        }
    }
    output = {};
    assert(!output.finish(999));
    output.submit(UINT32_MAX);
    output.submit(0);
    assert(output.finish(0) && output.finish(UINT32_MAX));
    puts("PASS DOUT banks, second master failure, rollback, duplex periods, stop and stale tokens");
}
