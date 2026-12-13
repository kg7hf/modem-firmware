/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Role "modem": the modem encoder/decoder, on modem-core-full.
//
// The A7-0 runs both the encoder and the decoder: the station is simplex, so
// it transmits or receives, never both.  So far the role has the encoder,
// one task:
//
//   - at start-up it renders a sounding and a scanning call with M141's
//     transmit render (tx_selftest.hpp) and prints each one's digest and
//     time (tools/tx_selftest_host.cpp prints the same digests on the PC);
//   - then it serves the control core's render requests through the
//     transmit render mailbox (link/tx_render.h): a TWAS or TIS sounding
//     from the station's own address, rendered into the transmit storage as
//     16-bit PCM and handed over by address;
//   - and between them it decodes the radio's receive audio, which the
//     control core forwards through the receive path's shared ring
//     (link/rx_shared.hpp), with modem-core-full's Ale2GReceptionDecoder,
//     and posts each reception back through the same region.
//
// The station is simplex: while it renders or transmits it does not
// receive, and the control core marks the gap.  A platform without the
// shared memory (the RT1170 until its M4 runs) stops after the self-test.
//
// The transmit storage is static: room for the longest transmission either
// render can be asked for (ale_tx_max_samples, a little over 60 s of 48 kHz
// float audio, 16 MB), in .bss.ext_ram: DDR on the DK1, the SDRAM on the
// RT1170 EVK.  The PCM is written over the front of the float samples it
// comes from.  A board whose image has that much memory defines
// MODEM_TX_RENDER; without it the role starts no tasks.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

#include "FreeRTOS.h"
#include "task.h"

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/time.hpp"
#include "link/rx_shared.hpp"
#include "link/tx_render.h"
#include "modem/m141/modulation/ale_tx_render.hpp"
#include "modem/m141/rx/reception_decoder.hpp"
#include "tx_selftest.hpp"

namespace modem
{

#if MODEM_TX_RENDER

namespace
{

constexpr std::uint32_t render_stack_words = 2048U;
constexpr UBaseType_t render_priority = tskIDLE_PRIORITY + 1U; // below the image service and the watchdog feeder
constexpr TickType_t request_poll = pdMS_TO_TICKS(2U);

// .bss.ext_ram: the board's large RAM outside the core's own memory (DDR on
// the DK1, where its .bss is anyway; SDRAM on the RT1170).
[[gnu::section(".bss.ext_ram")]] std::array<float, modem::m141::ale_tx_max_samples> tx_samples;
[[gnu::section(".bss.ext_ram")]] std::array<std::uint8_t, modem::m141::ale_tx_max_symbols> tx_symbols;

// One assembled frame per reception slot, for the M4's link station: the
// slot carries its address (DDR, which the M4 reads directly), and the frame
// stays put while the slot is full.
[[gnu::section(".bss.ext_ram")]] std::array<modem::m141::Ale2GReceivedFrame, rx_shared::reception_slots> slot_frames;

StaticTask_t render_task;
std::array<StackType_t, render_stack_words> render_stack;

// The receive path --------------------------------------------------------

using modem::m141::Ale2GReception;
using modem::m141::Ale2GReceptionKind;

[[nodiscard]] const char* kind_name(const Ale2GReceptionKind kind) noexcept
{
    switch (kind)
    {
    case Ale2GReceptionKind::sounding:
        return "sounding";
    case Ale2GReceptionKind::call:
        return "call";
    case Ale2GReceptionKind::partial_frame:
        break;
    }

    return "partial frame";
}

void copy_address(std::array<char, rx_shared::address_capacity>& to, const std::string_view from) noexcept
{
    to.fill('\0');
    std::memcpy(to.data(), from.data(), std::min(from.size(), to.size() - 1U));
}

// Each reception into the next free slot, for the control core; logged here.
class SlotSink final : public modem::m141::Ale2GReceptionSink
{
public:
    void bind(rx_shared::Region& shared) noexcept { mShared = &shared; }

    [[nodiscard]] modem::common::Status on_reception(const Ale2GReception& reception) noexcept override
    {
        log(reception);
        // A call or sounding ends the scan's signal hold.  A partial frame
        // does not, as in modem-terminal's scan coordinator: the station
        // keeps listening while words come, so a scan that joined a frame
        // late can still hear its repeat or the rest of the transmission.
        if (reception.kind != Ale2GReceptionKind::partial_frame)
        {
            mShared->receptions_heard = mShared->receptions_heard + 1U;
        }

        rx_shared::ReceptionSlot& slot = mShared->receptions[mNext];

        if (slot.full != 0U)
        {
            mShared->reception_drops = mShared->reception_drops + 1U;
            return {modem::common::StatusCode::busy, "every reception slot is full"};
        }

        std::atomic_thread_fence(std::memory_order_seq_cst); // full read before the slot is written
        slot_frames[mNext] = *reception.frame;
        hal::cache::clean(&slot_frames[mNext], sizeof(slot_frames[mNext]));
        slot.frame_address = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&slot_frames[mNext]));
        slot.deliverable = reception.deliverable ? 1U : 0U;
        slot.kind = static_cast<std::uint8_t>(reception.kind);
        slot.end_segment = static_cast<std::uint32_t>(reception.end.segment);
        slot.end_sample = reception.end.sample_index;
        copy_address(slot.origin, reception.origin_address);
        copy_address(slot.destination, reception.destination_address);
        slot.details = *reception.details;
        std::atomic_thread_fence(std::memory_order_seq_cst); // the slot before full
        slot.full = 1U;
        mNext = (mNext + 1U) % rx_shared::reception_slots;
        return modem::common::Status::success();
    }

    [[nodiscard]] modem::common::Status on_discontinuity(modem::m141::Ale2GSamplePosition /*next*/) noexcept override { return modem::common::Status::success(); }

    // The M4's link station validates replies itself (who, to whom, which
    // conclusion), so an intact addressed frame that lost only its leading
    // repeat is deliverable to it. A scanning receiver joins most calls that
    // way, and the receive stream loses a burst's first word after quiet
    // (kg7hf/modem-core-full#264). The display rules are unchanged.
    [[nodiscard]] bool accept_recovered_leading_repeat() const noexcept override { return true; }

private:
    static void log(const Ale2GReception& reception) noexcept
    {
        const modem::m141::Ale2GReceptionDetails& d = *reception.details;
        std::array<char, rx_shared::address_capacity> from{};
        std::array<char, rx_shared::address_capacity> to{};
        copy_address(from, reception.origin_address);
        copy_address(to, reception.destination_address);
        const unsigned words = d.local_quality ? static_cast<unsigned>(d.local_quality->word_count) : 0U;
        // The mean of the non-unanimous votes per word: 0 is every vote agreeing.
        const unsigned disagreements = d.local_quality ? static_cast<unsigned>(d.local_quality->mean_vote_disagreements) : 0U;
        hal::console::print("modem: heard a %s from %s%s%s, %u words, %u/48 vote disagreements%s\r\n", kind_name(reception.kind), from.data(), to[0] != '\0' ? " to " : "",
                            to.data(), words, disagreements, d.estimated_snr ? "" : ", no SNR");
    }

    rx_shared::Region* mShared = nullptr;
    std::size_t mNext = 0U;
};

SlotSink reception_sink;
modem::m141::Ale2GReceptionDecoder reception_decoder;
std::array<float, modem::m141::Ale2GReceptionDecoder::maximum_input_samples> receive_block{};
std::uint32_t receive_segment = 0U; // the ring segment being decoded; 0: none yet

// The receiver's load, reported every load_report_us: the samples decoded and
// the time spent decoding them, against the real time they cover.
constexpr std::uint64_t load_report_us = 30'000'000U;
std::uint64_t load_since_us = 0U;
std::uint64_t load_busy_us = 0U;
std::uint64_t load_samples = 0U;
std::uint64_t load_worst_call_us = 0U; // the longest single process_audio
std::uint64_t load_worst_wait_us = 0U; // the longest time between passes of the loop
std::uint64_t load_last_pass_us = 0U;

void report_load(const rx_shared::Region& shared) noexcept
{
    const std::uint64_t now = hal::time::now_us();

    if (load_last_pass_us != 0U)
    {
        load_worst_wait_us = std::max(load_worst_wait_us, now - load_last_pass_us);
    }

    load_last_pass_us = now;

    if (load_since_us == 0U)
    {
        load_since_us = now;
        return;
    }

    if (now - load_since_us < load_report_us)
    {
        return;
    }

    const std::uint64_t audio_us = load_samples * 1'000'000U / 48'000U;
    hal::console::print("modem: receiver: %lu samples in %lu s, decoding took %lu%% of their real time (longest call %lu ms, longest wait %lu ms); ring gaps %lu, dropped %lu\r\n",
                        static_cast<unsigned long>(load_samples), static_cast<unsigned long>((now - load_since_us) / 1'000'000U),
                        static_cast<unsigned long>((audio_us != 0U) ? (load_busy_us * 100U / audio_us) : 0U), static_cast<unsigned long>(load_worst_call_us / 1000U),
                        static_cast<unsigned long>(load_worst_wait_us / 1000U), static_cast<unsigned long>(shared.audio.gap_events),
                        static_cast<unsigned long>(shared.audio.dropped_samples));
    load_since_us = now;
    load_busy_us = 0U;
    load_samples = 0U;
    load_worst_call_us = 0U;
    load_worst_wait_us = 0U;
}

// The decoder's last accepted word, so each new one is counted once in the
// shared region (the M4 station holds the scan while words arrive).
std::optional<modem::m141::Ale2GSamplePosition> last_word{};

void count_words(rx_shared::Region& shared) noexcept
{
    const std::optional<modem::m141::Ale2GSamplePosition> word = reception_decoder.last_accepted_word();

    if (word && (!last_word || word->segment != last_word->segment || word->sample_index != last_word->sample_index))
    {
        last_word = word;
        shared.words_accepted = shared.words_accepted + 1U;
    }
}

void decode(rx_shared::AudioRing& ring, std::uint32_t& tail, const std::uint32_t until) noexcept
{
    while (tail != until)
    {
        const std::uint32_t count = std::min<std::uint32_t>(until - tail, static_cast<std::uint32_t>(receive_block.size()));

        for (std::uint32_t i = 0; i < count; ++i)
        {
            receive_block[i] = static_cast<float>((*rx_shared::samples())[(tail + i) & (rx_shared::audio_samples - 1U)]) / 32768.0F;
        }

        const std::uint64_t started = hal::time::now_us();
        static_cast<void>(reception_decoder.process_audio(std::span{receive_block}.first(count)));
        const std::uint64_t took = hal::time::now_us() - started;
        load_busy_us += took;
        load_worst_call_us = std::max(load_worst_call_us, took);
        load_samples += count;
        count_words(*rx_shared::region());
        tail += count;
        std::atomic_thread_fence(std::memory_order_seq_cst); // the samples read before the ring is told
        ring.tail = tail;
    }
}

// What the ring holds now, decoded.  A new segment finishes the old one at
// its end, then tells the decoder the input jumped.
void receive(rx_shared::Region& shared) noexcept
{
    rx_shared::AudioRing& ring = shared.audio;
    const std::uint32_t segment = ring.segment;
    std::atomic_thread_fence(std::memory_order_seq_cst); // segment before what it publishes
    const std::uint32_t segment_head = ring.segment_head;
    const std::uint32_t head = ring.head;
    std::uint32_t tail = ring.tail;

    if (segment == 0U)
    {
        return; // nothing forwarded yet
    }

    if (segment != receive_segment)
    {
        if (receive_segment != 0U && static_cast<std::int32_t>(segment_head - tail) >= 0)
        {
            decode(ring, tail, segment_head);
        }

        tail = segment_head;
        ring.tail = tail;

        if (receive_segment != 0U)
        {
            static_cast<void>(reception_decoder.notify_gap({segment, 0U}));
        }

        receive_segment = segment;
    }

    decode(ring, tail, head);
}

void report(modem_tx::Transmission transmission, const modem_tx::Digest& digest, TickType_t ticks) noexcept
{
    if (!digest.ok)
    {
        hal::console::print("modem: tx %s failed: %s\r\n", modem_tx::name(transmission), digest.error);
        return;
    }

    hal::console::print("modem: tx %s: %u symbols %08lx, %u samples %08lx, peak %d, %lu ms\r\n", modem_tx::name(transmission),
                        static_cast<unsigned>(digest.symbols), static_cast<unsigned long>(digest.symbol_hash),
                        static_cast<unsigned>(digest.samples), static_cast<unsigned long>(digest.sample_hash), digest.peak,
                        static_cast<unsigned long>(ticks * portTICK_PERIOD_MS));
}

void selftest() noexcept
{
    for (const auto transmission : {modem_tx::Transmission::sounding, modem_tx::Transmission::scanning_call})
    {
        const TickType_t start = xTaskGetTickCount();
        const modem_tx::Digest digest = modem_tx::render(transmission, {.samples = tx_samples, .symbols = tx_symbols});
        report(transmission, digest, xTaskGetTickCount() - start);
    }
}

// The rendered float samples as 16-bit PCM, written over their own front:
// sample i is read before bytes 2i..2i+1 are written, and those bytes lie
// in samples already read.
std::int16_t* to_pcm16(const std::size_t count) noexcept
{
    auto* const bytes = reinterpret_cast<std::byte*>(tx_samples.data());

    for (std::size_t i = 0U; i < count; ++i)
    {
        const std::int16_t value = modem_tx::pcm16(tx_samples[i]);
        std::memcpy(bytes + (2U * i), &value, sizeof(value));
    }

    return reinterpret_cast<std::int16_t*>(bytes);
}

void answer(TxRenderMailbox_t& box, const std::uint32_t request, const std::int32_t status, const std::int16_t* const pcm, const std::uint32_t count,
            const std::string_view error) noexcept
{
    box.status = status;
    box.samples = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(pcm));
    box.count = count;
    const std::size_t length = std::min(error.size(), static_cast<std::size_t>(txrERROR_MAX - 1U));
    std::memcpy(box.error, error.data(), length);
    box.error[length] = '\0';
    std::atomic_thread_fence(std::memory_order_seq_cst); // the answer before done
    box.done = request;
}

// The link station's frame (the frame block): played once, or as a scanning
// call whose leading words fill duration_s.
void serve_frame(TxRenderMailbox_t& box, const std::uint32_t request, const std::uint32_t kind, const std::uint32_t seconds) noexcept
{
    const TxRenderFrame_t* const block = pxTxRenderFrame();
    const std::uint32_t count = (block != nullptr) ? block->count : 0U;
    const std::uint32_t scanning = (block != nullptr) ? block->scanning_words : 0U;

    if (count == 0U || count > txrFRAME_WORDS_MAX || (kind == txrKIND_SCANNING_CALL && (scanning == 0U || scanning > count)))
    {
        answer(box, request, -1, nullptr, 0U, "the frame block is empty or malformed");
        return;
    }

    modem::m141::Ale2GFrame frame{};

    for (std::uint32_t i = 0U; i < count; ++i)
    {
        if (!frame.add_word(block->words[i] & 0x00FF'FFFFU).is_ok())
        {
            answer(box, request, -1, nullptr, 0U, "the frame block does not fit a frame");
            return;
        }
    }

    const TickType_t start = xTaskGetTickCount();
    const modem::m141::AleTxStorage storage{.samples = tx_samples, .symbols = tx_symbols};
    const auto rendered = (kind == txrKIND_SCANNING_CALL) ? modem::m141::render_ale_scanning_call_into(frame, scanning, seconds, storage)
                                                          : modem::m141::render_ale_playback_into(frame, 1U, storage);

    if (!rendered)
    {
        hal::console::print("modem: %u-word %s refused: %s\r\n", static_cast<unsigned>(count), (kind == txrKIND_SCANNING_CALL) ? "scanning call" : "frame",
                            rendered.error().message);
        answer(box, request, -1, nullptr, 0U, rendered.error().message);
        return;
    }

    const std::size_t samples = rendered.value();
    const std::int16_t* const pcm = to_pcm16(samples);
    hal::cache::clean(pcm, samples * sizeof(std::int16_t));
    answer(box, request, 0, pcm, static_cast<std::uint32_t>(samples), {});
    hal::console::print("modem: %u-word %s: %u ms of audio rendered in %lu ms\r\n", static_cast<unsigned>(count),
                        (kind == txrKIND_SCANNING_CALL) ? "scanning call" : "frame", static_cast<unsigned>(samples / 48U),
                        static_cast<unsigned long>((xTaskGetTickCount() - start) * portTICK_PERIOD_MS));
}

void serve(TxRenderMailbox_t& box, const std::uint32_t request) noexcept
{
    std::atomic_thread_fence(std::memory_order_seq_cst); // request before the fields it publishes
    const std::uint32_t kind = box.kind;
    const std::uint32_t seconds = box.duration_s;
    std::array<char, txrOWN_ADDRESS_MAX> own{};
    std::memcpy(own.data(), box.own_address, own.size() - 1U);
    const std::string_view own_address{own.data()};

    if (kind == txrKIND_FRAME || kind == txrKIND_SCANNING_CALL)
    {
        serve_frame(box, request, kind, seconds);
        return;
    }

    if (kind != txrKIND_SOUNDING_TWAS && kind != txrKIND_SOUNDING_TIS)
    {
        answer(box, request, -1, nullptr, 0U, "unknown transmission kind");
        return;
    }

    const char* const conclusion = (kind == txrKIND_SOUNDING_TIS) ? "TIS" : "TWAS";
    const TickType_t start = xTaskGetTickCount();
    const auto rendered = modem_tx::render_sounding((kind == txrKIND_SOUNDING_TIS) ? modem::m141::Ale2GWordType::tis : modem::m141::Ale2GWordType::twas,
                                                    own_address, seconds, {.samples = tx_samples, .symbols = tx_symbols});

    if (!rendered)
    {
        hal::console::print("modem: %s sounding from %s refused: %s\r\n", conclusion, own.data(), rendered.error().message);
        answer(box, request, -1, nullptr, 0U, rendered.error().message);
        return;
    }

    const std::size_t count = rendered.value();
    const std::int16_t* const pcm = to_pcm16(count);
    hal::cache::clean(pcm, count * sizeof(std::int16_t));
    answer(box, request, 0, pcm, static_cast<std::uint32_t>(count), {});
    hal::console::print("modem: %s sounding from %s: %u samples (%u ms of audio) rendered in %lu ms\r\n", conclusion, own.data(),
                        static_cast<unsigned>(count), static_cast<unsigned>(count / 48U),
                        static_cast<unsigned long>((xTaskGetTickCount() - start) * portTICK_PERIOD_MS));
}

#if MODEM_RX_BENCH
// The receiver's cost on this core, with no radio attached (a board whose
// receive path is not wired yet): the shared decoder over 10 s of noise, then
// over a rendered 10 s TWAS sounding from TEST1 in noise with 1 s of noise
// either side, timed, with what it heard. Run once at start; it delays the
// render service by roughly the decode time.
class BenchSink final : public modem::m141::Ale2GReceptionSink
{
public:
    [[nodiscard]] modem::common::Status on_reception(const Ale2GReception& reception) noexcept override
    {
        std::array<char, rx_shared::address_capacity> from{};
        copy_address(from, reception.origin_address);
        hal::console::print("modem: bench heard a %s from %s, %u words\r\n", kind_name(reception.kind), from.data(),
                            reception.details->local_quality ? static_cast<unsigned>(reception.details->local_quality->word_count) : 0U);
        ++heard;
        return modem::common::Status::success();
    }

    [[nodiscard]] modem::common::Status on_discontinuity(modem::m141::Ale2GSamplePosition /*next*/) noexcept override { return modem::common::Status::success(); }

    unsigned heard = 0U;
};

BenchSink bench_sink;

// Approximately Gaussian (twelve uniforms), rms `rms`; deterministic.
[[nodiscard]] float noise_sample(std::uint32_t& state, const float rms) noexcept
{
    float sum = 0.0F;

    for (int i = 0; i < 12; ++i)
    {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        sum += static_cast<float>(state) * (1.0F / 4294967296.0F);
    }

    return (sum - 6.0F) * rms;
}

// Decode `samples` samples, block by block: noise of `rms`, plus the rendered
// sounding where `sounding` (offset into it) is in range. The time spent, and
// the longest call, in microseconds.
void bench_decode(const char* const what, const std::size_t samples, const float rms, const std::size_t sounding_start, const std::size_t sounding_count,
                  std::uint32_t& state) noexcept
{
    std::uint64_t busy = 0U;
    std::uint64_t worst = 0U;

    for (std::size_t at = 0U; at < samples; at += receive_block.size())
    {
        const std::size_t count = std::min(receive_block.size(), samples - at);

        for (std::size_t i = 0U; i < count; ++i)
        {
            const std::size_t n = at + i;
            float value = noise_sample(state, rms);

            if (n >= sounding_start && n - sounding_start < sounding_count)
            {
                value += tx_samples[n - sounding_start];
            }

            receive_block[i] = value;
        }

        const std::uint64_t started = hal::time::now_us();
        static_cast<void>(reception_decoder.process_audio(std::span{receive_block}.first(count)));
        const std::uint64_t took = hal::time::now_us() - started;
        busy += took;
        worst = std::max(worst, took);
    }

    const std::uint64_t audio_us = (1'000'000ULL * samples) / 48'000U;
    hal::console::print("modem: bench %s: %u ms of audio decoded in %u ms, %u%% of real time (longest call %u ms)\r\n", what,
                        static_cast<unsigned>(audio_us / 1000U), static_cast<unsigned>(busy / 1000U), static_cast<unsigned>((100U * busy) / audio_us),
                        static_cast<unsigned>(worst / 1000U));
}

void rx_bench() noexcept
{
    if (!reception_decoder.open(bench_sink).is_ok())
    {
        hal::console::write("modem: bench: the decoder did not open\r\n");
        return;
    }

    std::uint32_t state = 0x1234'5678U;
    hal::console::write("modem: bench: decoding 10 s of noise, then a TWAS sounding in noise (no radio)\r\n");
    bench_decode("noise", 10U * 48'000U, 0.1F, 0U, 0U, state);

    const auto rendered = modem_tx::render_sounding(modem::m141::Ale2GWordType::twas, "TEST1", 10U, {.samples = tx_samples, .symbols = tx_symbols});

    if (!rendered)
    {
        hal::console::print("modem: bench: the sounding did not render: %s\r\n", rendered.error().message);
        return;
    }

    const std::size_t count = rendered.value();
    bench_decode("sounding", count + (2U * 48'000U), 0.05F, 48'000U, count, state);
    static_cast<void>(reception_decoder.finish());
    hal::console::print("modem: bench done: %u reception(s)\r\n", bench_sink.heard);
}
#endif

void render_service(void* const parameter) noexcept
{
    selftest();
#if MODEM_RX_BENCH
    rx_bench();
#endif

    auto* const box = static_cast<TxRenderMailbox_t*>(parameter);

    if (box == nullptr)
    {
        vTaskDelete(nullptr);
        return;
    }

    std::uint32_t served = 0U;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    box->magic = txrMAGIC;
    hal::console::write("modem: transmit render service ready\r\n");

    rx_shared::Region* const shared = rx_shared::region();

    if (shared != nullptr)
    {
        reception_sink.bind(*shared);

        if (reception_decoder.open(reception_sink).is_ok())
        {
            std::atomic_thread_fence(std::memory_order_seq_cst);
            shared->magic = rx_shared::magic;
            hal::console::write("modem: receiver ready (modem-core-full Ale2GReceptionDecoder)\r\n");
        }
    }

    for (;;)
    {
        const std::uint32_t request = box->request;

        if (request != 0U && request != served)
        {
            served = request;
            serve(*box, request);
        }

        if (shared != nullptr && shared->magic == rx_shared::magic)
        {
            receive(*shared);
            report_load(*shared);
        }

        vTaskDelay(request_poll);
    }
}

} // namespace

void start() noexcept
{
    // Nothing the control core reads is left from before this boot.
    TxRenderMailbox_t* const box = pxTxRenderMailbox();

    if (box != nullptr)
    {
        std::memset(box, 0, sizeof(*box));
    }

    if (rx_shared::Region* const shared = rx_shared::region(); shared != nullptr)
    {
        std::memset(static_cast<void*>(shared), 0, sizeof(*shared));
    }

    hal::console::print("modem: transmit storage %u KB\r\n", static_cast<unsigned>((sizeof(tx_samples) + sizeof(tx_symbols)) / 1024U));
    xTaskCreateStatic(render_service, "tx render", render_stack.size(), box, render_priority, render_stack.data(), &render_task);
}

#else

void start() noexcept
{
    hal::console::write("modem: no transmit storage on this board, no tasks yet\r\n");
}

#endif

} // namespace modem
