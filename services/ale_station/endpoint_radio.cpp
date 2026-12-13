/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The endpoint's radio operations, ALE1 1.1 (docs/design/radio-selection.md):
// ReadRadio (the catalog, the saved setup and the binding) and ApplyRadio
// (a setup saved, then handed to the radio service through the radio
// select). Offered only to a session that negotiated 1.1.

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>

#include "endpoint.hpp"
#include "endpoint_result.hpp"
#include "link/radio_select.hpp"

namespace ale_station
{

namespace
{

using ale1::Phase;
using ale1::Status;
using radio_select::Model;
using radio_select::Setup;

constexpr std::uint8_t civ_address_min = 0x01U;
constexpr std::uint8_t civ_address_max = 0xDFU;

bool takes_baud(const Model& model, const std::uint32_t baud) noexcept
{
    return baud != 0U && std::find(model.bauds.begin(), model.bauds.end(), baud) != model.bauds.end();
}

bool stop_bits_allowed(const Model& model, const std::uint8_t stop_bits) noexcept
{
    return (stop_bits == 1U && (model.stop_bits & radio_select::stop_bits_one) != 0U) || (stop_bits == 2U && (model.stop_bits & radio_select::stop_bits_two) != 0U);
}

bool has_bit(const std::uint8_t bits, const std::uint8_t bit) noexcept
{
    return bit < 8U && (bits & (1U << bit)) != 0U;
}

// A setup against the catalog (section 3's rules), into errors.
void check_setup(const Setup& setup, const std::span<const Model> catalog, settings::Errors& errors) noexcept
{
    if (setup.model == radio_select::model_automatic)
    {
        if (setup.baud != 0U || setup.stop_bits != 0U || setup.ptt != 0U || setup.civ_address != 0U || setup.use_tuner || setup.audio_path != 0U)
        {
            errors.add(settings::field::radio_model, Status::invalid);
        }
        return;
    }

    const Model* const model = radio_select::find(catalog, setup.model);

    if (model == nullptr)
    {
        errors.add(settings::field::radio_model, Status::unsupported);
        return;
    }

    if (!takes_baud(*model, setup.baud))
    {
        errors.add(settings::field::radio_baud, Status::invalid);
    }
    if (!stop_bits_allowed(*model, setup.stop_bits))
    {
        errors.add(settings::field::radio_stop_bits, Status::invalid);
    }
    if (!has_bit(model->ptt_methods, setup.ptt))
    {
        errors.add(settings::field::radio_ptt, Status::unsupported);
    }

    const bool civ = model->protocol == radio_select::Protocol::icom_civ;
    if ((civ && (setup.civ_address < civ_address_min || setup.civ_address > civ_address_max)) || (!civ && setup.civ_address != 0U))
    {
        errors.add(settings::field::radio_civ_address, Status::invalid);
    }
    if (setup.use_tuner && !model->tuner)
    {
        errors.add(settings::field::radio_tuner, Status::unsupported);
    }
    if (!has_bit(model->audio_paths, setup.audio_path))
    {
        errors.add(settings::field::radio_audio_path, Status::unsupported);
    }
}

void write_model(ale1::Writer& out, const Model& model) noexcept
{
    out.u16(model.id);
    out.text(model.name);
    out.u8(static_cast<std::uint8_t>(model.protocol));
    const auto count = static_cast<std::uint8_t>(std::count_if(model.bauds.begin(), model.bauds.end(), [](const std::uint32_t baud) { return baud != 0U; }));
    out.u8(count);
    for (std::uint8_t i = 0; i < count; ++i)
    {
        out.u32(model.bauds[i]);
    }
    out.u32(model.default_baud);
    out.u8(model.stop_bits);
    out.u8(model.default_stop_bits);
    out.u8(model.ptt_methods);
    out.boolean(model.civ_address != 0U);
    if (model.civ_address != 0U)
    {
        out.u8(model.civ_address);
    }
    out.boolean(model.tuner);
    out.u8(model.audio_paths);
    out.boolean(model.usb_auto);
}

void write_setup(ale1::Writer& out, const Setup& setup) noexcept
{
    out.u16(setup.model);
    out.u32(setup.baud);
    out.u8(setup.stop_bits);
    out.u8(setup.ptt);
    out.boolean(setup.civ_address != 0U);
    if (setup.civ_address != 0U)
    {
        out.u8(setup.civ_address);
    }
    out.boolean(setup.use_tuner);
    out.u8(setup.audio_path);
}

} // namespace

bool Endpoint::radio_offered() const noexcept
{
    return mMinor >= ale1::minor_radio && radio_select::attached() != nullptr;
}

// The saved setup (or automatic) handed to the radio service, once, from the
// first service() call: the service binds nothing until then.
void Endpoint::start_radio() noexcept
{
    mRadioStarted = true;
    const radio_select::Selector* const selector = radio_select::attached();

    if (selector == nullptr)
    {
        return;
    }

    RadioRecord loaded{};

    if (mStorage.radio_store != nullptr && mStorage.radio_store->load(loaded))
    {
        settings::Errors errors;
        check_setup(loaded.setup, selector->catalog(), errors);

        if (errors.empty())
        {
            mRadio = loaded;
        }
        else
        {
            mIdentity.log("control: saved radio setup revision %u is not valid for this firmware; automatic\r\n", static_cast<unsigned>(loaded.revision));
        }
    }

    const radio_select::Model* const model = radio_select::find(selector->catalog(), mRadio.setup.model);
    mIdentity.log("control: radio setup %s (revision %u)\r\n", (model != nullptr) ? model->name : "automatic", static_cast<unsigned>(mRadio.revision));
    selector->choose(mRadio.setup);
}

std::uint16_t Endpoint::radio_apply_inhibit() const noexcept
{
    const bool busy = mStation.receive_phase() != ReceivePhase::stopped || !mStation.idle() || mStation.sounding();
    return busy ? inhibit::busy : (!mStorage.radio_store->available() ? inhibit::runtime_fault : inhibit::none);
}

void Endpoint::answer_read_radio(const Request& request) noexcept
{
    if (!request.payload.empty())
    {
        reply(request, Phase::rejected, Status::invalid, "ReadRadio has no payload");
        return;
    }

    const radio_select::Selector& selector = *radio_select::attached();
    const std::span<const Model> catalog = selector.catalog();
    const radio_select::Binding binding = selector.binding();
    const std::uint16_t inhibit_apply = radio_apply_inhibit();

    Result result{*this, request, mSession};
    ale1::Writer& out = result.out();
    outcome(out, Phase::completed, Status::ok, {});
    out.u8(static_cast<std::uint8_t>(std::min<std::size_t>(catalog.size(), 8U)));
    for (std::size_t i = 0; i < std::min<std::size_t>(catalog.size(), 8U); ++i)
    {
        write_model(out, catalog[i]);
    }
    out.boolean(mRadio.present());
    if (mRadio.present())
    {
        out.u64(mRadio.revision);
        write_setup(out, mRadio.setup);
    }
    out.u8(static_cast<std::uint8_t>(binding.state));
    out.u16(binding.model);
    out.u16(binding.usb_vid);
    out.u16(binding.usb_pid);
    out.u8(binding.port);
    out.u8(binding.radio_state);
    out.text(std::string_view{binding.reason.data()});
    out.boolean(inhibit_apply == inhibit::none);
    out.u16(inhibit_apply);
    result.finish();
}

void Endpoint::answer_apply_radio(const Request& request) noexcept
{
    ale1::Reader in{request.payload};
    const ScopeIn scope{in.u64(), in.u64(), in.u64(), in.u64(), in.u64()};
    Setup setup{};
    setup.model = in.u16();
    setup.baud = in.u32();
    setup.stop_bits = in.u8();
    setup.ptt = in.u8();
    const bool has_civ = in.boolean();
    setup.civ_address = has_civ ? in.u8() : 0U;
    setup.use_tuner = in.boolean();
    setup.audio_path = in.u8();

    if (!in.finished() || (has_civ && setup.civ_address == 0U))
    {
        refuse(request, Status::invalid, "ApplyRadio takes a Scope and a RadioSetup", {});
        return;
    }

    if (!check_scope(request, scope, need_epoch))
    {
        return;
    }

    const radio_select::Selector& selector = *radio_select::attached();
    settings::Errors errors;
    check_setup(setup, selector.catalog(), errors);

    if (!errors.empty())
    {
        refuse(request, Status::invalid, "the radio setup is not valid for this firmware's catalog", errors.list());
        return;
    }

    if (const std::uint16_t inhibit_apply = radio_apply_inhibit(); inhibit_apply != inhibit::none)
    {
        refuse(request, inhibit_apply == inhibit::busy ? Status::busy : Status::unavailable,
               inhibit_apply == inhibit::busy ? "stop receive, the scan and any transmission before changing the radio" : "no storage for the radio setup on this board", {});
        return;
    }

    reply(request, Phase::accepted, Status::ok, {});

    const RadioRecord next{mRadio.revision + 1U, setup};

    if (!mStorage.radio_store->save(next))
    {
        mIdentity.log("control: saving radio setup revision %u failed; the saved setup is unchanged\r\n", static_cast<unsigned>(next.revision));
        reply(request, Phase::failed, Status::persistence_failure, "the card write failed; the saved radio setup is unchanged");
        return;
    }

    mRadio = next;
    const Model* const model = radio_select::find(selector.catalog(), setup.model);
    mIdentity.log("control: radio setup revision %u saved: %s\r\n", static_cast<unsigned>(next.revision), (model != nullptr) ? model->name : "automatic");
    selector.choose(setup);
    publish_config();
    reply(request, Phase::completed, Status::ok, {});
}

} // namespace ale_station
