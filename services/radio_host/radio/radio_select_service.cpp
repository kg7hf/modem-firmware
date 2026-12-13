/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio service's side of the radio select (radio_select_service.h,
// link/radio_select.hpp): the catalog, the setup in force and the binding.
//
// The control task hands over setups and reads the binding; the radio
// service's task reads the setup and reports the binding. Both copies are
// small and taken in a critical section.

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "FreeRTOS.h"
#include "task.h"

#include "link/radio_select.hpp"

extern "C"
{
#include "radio_civ.h"
#include "radio_select_service.h"
}

namespace
{

using radio_select::Binding;
using radio_select::BindingState;
using radio_select::Model;
using radio_select::Protocol;
using radio_select::Setup;

constexpr std::uint8_t ic9100_civ_address = 0x7CU; // the IC-9100's default CI-V address
constexpr std::uint8_t simulator_civ_address = 0x7CU;

// The radios this firmware drives. The FT-817 is never automatic: its
// Digirig interface is a CP2102 with the IC-9100's USB identity.
constexpr std::array<Model, 3> catalog_models{{
    {radio_select::model_ic9100, "Icom IC-9100", Protocol::icom_civ, {{4800U, 9600U, 19200U, 0U}}, 19200U, radio_select::stop_bits_one, 1U, 1U << radio_select::ptt_cat,
     ic9100_civ_address, true, 1U << radio_select::audio_radio, radio_select::audio_radio, true},
    {radio_select::model_ft817, "Yaesu FT-817", Protocol::yaesu_cat, {{4800U, 9600U, 38400U, 0U}}, 4800U, radio_select::stop_bits_one | radio_select::stop_bits_two, 2U,
     1U << radio_select::ptt_cat, 0U, false, (1U << radio_select::audio_data_jack) | (1U << radio_select::audio_mic_jack), radio_select::audio_data_jack, false},
    {radio_select::model_simulator, "RT1170 radio simulator", Protocol::icom_civ, {{19200U, 0U, 0U, 0U}}, 19200U, radio_select::stop_bits_one, 1U, 1U << radio_select::ptt_cat,
     simulator_civ_address, true, 1U << radio_select::audio_radio, radio_select::audio_radio, true},
}};

// The USB devices that carry each model's control port.
struct Identity
{
    std::uint16_t model;
    std::uint16_t vid;
    std::uint16_t pid;
    bool paired_ports;
};

constexpr std::array<Identity, 3> identities{{
    {radio_select::model_ic9100, 0x10C4U, 0xEA60U, true},     // TUSB2046 hub, 2x CP2102 (vendor class), PCM2901 (UAC1)
    {radio_select::model_ft817, 0x10C4U, 0xEA60U, false},     // Digirig Mobile: one CP2102, C-Media audio
    {radio_select::model_simulator, 0xCAFEU, 0x4012U, false}, // waveform-generator-full's radio build: CDC-ACM, UAC2
}};

Setup setup{};
bool ready = false;
bool changed = false;
Binding binding{};

void set_reason(Binding& target, const char* const reason) noexcept
{
    target.reason = {};
    if (reason != nullptr)
    {
        const std::string_view text{reason};
        std::copy_n(text.begin(), std::min(text.size(), target.reason.size() - 1U), target.reason.begin());
    }
}

void publish(const Binding& next) noexcept
{
    taskENTER_CRITICAL();
    binding = next;
    taskEXIT_CRITICAL();
}

std::span<const Model> catalog() noexcept
{
    return catalog_models;
}

void choose(const Setup& next) noexcept
{
    taskENTER_CRITICAL();
    setup = next;
    ready = true;
    changed = true;
    taskEXIT_CRITICAL();
}

Binding read_binding() noexcept
{
    taskENTER_CRITICAL();
    Binding copy = binding;
    taskEXIT_CRITICAL();

    if (copy.state == BindingState::bound)
    {
        copy.radio_state = static_cast<std::uint8_t>(xRadioCivState());
    }

    return copy;
}

const radio_select::Selector selector{catalog, choose, read_binding};

} // namespace

extern "C" bool xRadioSelectReady(void)
{
    taskENTER_CRITICAL();
    const bool chosen = ready;
    taskEXIT_CRITICAL();
    return chosen;
}

extern "C" bool xRadioSelectTakeChange(void)
{
    taskENTER_CRITICAL();
    const bool take = changed;
    changed = false;
    taskEXIT_CRITICAL();
    return take;
}

extern "C" bool xRadioSelectPlan(const uint16_t usVID, const uint16_t usPID, RadioBindPlan_t* const pxPlan)
{
    taskENTER_CRITICAL();
    const Setup chosen = setup;
    taskEXIT_CRITICAL();

    for (const Identity& identity : identities)
    {
        const Model* const model = radio_select::find(catalog_models, identity.model);
        const bool wanted = (chosen.model == radio_select::model_automatic) ? model->usb_auto : (model->id == chosen.model);

        if (!wanted || identity.vid != usVID || identity.pid != usPID)
        {
            continue;
        }

        const bool automatic = chosen.model == radio_select::model_automatic;
        pxPlan->usModel = model->id;
        pxPlan->pcName = model->name;
        pxPlan->eProtocol = (model->protocol == Protocol::yaesu_cat) ? eRadioProtocolYaesuCat : eRadioProtocolIcomCiv;
        pxPlan->xPairedPorts = identity.paired_ports;
        pxPlan->ulBaud = automatic ? model->default_baud : chosen.baud;
        pxPlan->ucStopBits = automatic ? model->default_stop_bits : chosen.stop_bits;
        pxPlan->ucCivAddress = automatic ? model->civ_address : chosen.civ_address;
        pxPlan->xUseTuner = automatic ? model->tuner : chosen.use_tuner;
        pxPlan->ucAudioPath = automatic ? model->default_audio_path : chosen.audio_path;
        return true;
    }

    return false;
}

extern "C" void vRadioSelectBound(const RadioBindPlan_t* const pxPlan, const uint16_t usVID, const uint16_t usPID, const uint8_t ucPort)
{
    Binding next{};
    next.state = BindingState::bound;
    next.model = pxPlan->usModel;
    next.usb_vid = usVID;
    next.usb_pid = usPID;
    next.port = ucPort;
    publish(next);
}

extern "C" void vRadioSelectWaiting(const char* const pcReason)
{
    Binding next{};
    next.state = BindingState::waiting;
    set_reason(next, pcReason);
    publish(next);
}

extern "C" void vRadioSelectRefused(const uint16_t usModel, const uint16_t usVID, const uint16_t usPID, const char* const pcReason)
{
    Binding next{};
    next.state = BindingState::refused;
    next.model = usModel;
    next.usb_vid = usVID;
    next.usb_pid = usPID;
    set_reason(next, pcReason);
    publish(next);
}

extern "C" void vRadioSelectAttach(void)
{
    radio_select::attach(selector);
}
