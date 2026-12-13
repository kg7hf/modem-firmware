/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The transmit render's self-test on the PC: prints the digests the A7 prints
// at start-up ("modem: tx ..."), so the two can be compared.  How to build
// and run it: roles/modem/README.md.

#include <cstdio>
#include <vector>

#include "tx_selftest.hpp"

int main()
{
    std::vector<float> samples(modem::m141::ale_tx_max_samples);
    std::vector<std::uint8_t> symbols(modem::m141::ale_tx_max_symbols);
    int status = 0;

    for (const auto transmission : {modem_tx::Transmission::sounding, modem_tx::Transmission::scanning_call})
    {
        const modem_tx::Digest d = modem_tx::render(transmission, {.samples = samples, .symbols = symbols});

        if (!d.ok)
        {
            std::printf("modem: tx %s failed: %s\n", modem_tx::name(transmission), d.error);
            status = 1;
            continue;
        }

        std::printf("modem: tx %s: %u symbols %08lx, %u samples %08lx, peak %d\n", modem_tx::name(transmission),
                    static_cast<unsigned>(d.symbols), static_cast<unsigned long>(d.symbol_hash), static_cast<unsigned>(d.samples),
                    static_cast<unsigned long>(d.sample_hash), d.peak);
    }

    return status;
}
