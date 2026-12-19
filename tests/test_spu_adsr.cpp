#include <nemesis/mips/spu_adsr.hpp>

#include <cstdint>
#include <iostream>

auto test_spu_adsr() -> bool {
    using namespace nemesis::mips;
    SpuAdsrEnvelope envelope;

    envelope.start(0x000FU, 0x0000U);
    if (envelope.phase() != SpuAdsrPhase::attack || envelope.envelope() != 0U) {
        std::cerr << "[SPU-ADSR-TEST] attack initialization failed\n";
        return false;
    }

    (void)envelope.tick();
    if (envelope.envelope() != 14336U) {
        std::cerr << "[SPU-ADSR-TEST] first attack step failed\n";
        return false;
    }
    (void)envelope.tick();
    (void)envelope.tick();
    (void)envelope.tick();
    if (envelope.envelope() != 32767U ||
        envelope.phase() != SpuAdsrPhase::sustain) {
        std::cerr << "[SPU-ADSR-TEST] attack completion/sustain transition failed\n";
        return false;
    }

    envelope.key_off();
    if (envelope.phase() != SpuAdsrPhase::release) {
        std::cerr << "[SPU-ADSR-TEST] key-off did not start release\n";
        return false;
    }
    (void)envelope.tick();
    if (envelope.envelope() != 16383U) {
        std::cerr << "[SPU-ADSR-TEST] release first step failed\n";
        return false;
    }
    (void)envelope.tick();
    if (envelope.envelope() != 0U ||
        envelope.phase() != SpuAdsrPhase::off) {
        std::cerr << "[SPU-ADSR-TEST] release completion failed\n";
        return false;
    }

    envelope.start(0x000FU, 0x0000U);
    (void)envelope.tick();
    envelope.key_off();
    (void)envelope.tick();
    if (envelope.envelope() != 0U ||
        envelope.phase() != SpuAdsrPhase::off) {
        std::cerr << "[SPU-ADSR-TEST] key-off during attack failed\n";
        return false;
    }

    envelope.set_envelope(0x4000U);
    if (envelope.envelope() != 0x4000U) {
        std::cerr << "[SPU-ADSR-TEST] manual envelope write failed\n";
        return false;
    }
    envelope.reset();
    if (envelope.envelope() != 0U ||
        envelope.phase() != SpuAdsrPhase::off) {
        std::cerr << "[SPU-ADSR-TEST] reset failed\n";
        return false;
    }
    return true;
}
