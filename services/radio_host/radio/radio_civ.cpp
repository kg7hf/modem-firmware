/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The radio's control (radio_civ.h, radio_civ.hpp): radio-control-full's
// driver for the bound model (IcomCiv or YaesuFt817, behind Radio&) and
// ChannelControl over the radio's USB host serial port (RadioLink_t), timed
// by FreeRTOS.
//
// The protocols, with every read-back and refusal, and the station's steps
// around scanning and keying are the shared copies in
// externals/radio-control-full; this file only binds them to the firmware.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "FreeRTOS.h"
#include "task.h"

#include "radio_control/channel_control.hpp"
#include "radio_control/icom/icom_civ.hpp"
#include "radio_control/yaesu/yaesu_ft817.hpp"

#include "link/radio_select.hpp"
#include "radio_civ.hpp"

extern "C"
{
#include "radio_civ.h"
#include "radio_host_port.h"
}

namespace
{

using radio_control::ChannelControl;
using radio_control::IcomCiv;
using radio_control::Radio;
using radio_control::RadioControlState;
using radio_control::Result;
using radio_control::Status;
using radio_control::StatusCode;
using radio_control::YaesuFt817;

constexpr std::uint32_t write_timeout_ms = 100U;
constexpr std::uint8_t controller_address = 0xE0U;
constexpr Status not_connected{StatusCode::unavailable, "no radio connected"};

// RadioLink_t (a TinyUSB CDC host port, radio_link.c) as a SerialLink.
// radio_link.c configures and opens the port; open() only reports it.
class UsbSerialLink final : public radio_control::SerialLink
{
public:
    void bind(const RadioLink_t* link) noexcept { mLink = link; }

    [[nodiscard]] Status open(const char* /*device*/, std::uint32_t /*baud*/) noexcept override
    {
        return is_open() ? Status::success() : Status{StatusCode::unavailable, "radio control port not connected"};
    }

    [[nodiscard]] bool is_open() const noexcept override { return (mLink != nullptr) && mLink->pxIsOpen(mLink->pvLink); }

    [[nodiscard]] Result<std::size_t> read_available(std::span<std::byte> output) noexcept override
    {
        if (mLink == nullptr)
        {
            return Status{StatusCode::io_error, "radio control port gone"};
        }

        const std::int32_t count = mLink->pxRead(mLink->pvLink, reinterpret_cast<std::uint8_t*>(output.data()), static_cast<std::uint32_t>(output.size()));

        if (count < 0)
        {
            return Status{StatusCode::io_error, "radio control port gone"};
        }

        return static_cast<std::size_t>(count);
    }

    [[nodiscard]] Status write_all(std::span<const std::byte> bytes) noexcept override
    {
        if ((mLink == nullptr) || !mLink->pxWrite(mLink->pvLink, reinterpret_cast<const std::uint8_t*>(bytes.data()), static_cast<std::uint32_t>(bytes.size()), write_timeout_ms))
        {
            return Status{StatusCode::io_error, "radio control write failed"};
        }

        return Status::success();
    }

    [[nodiscard]] Status close_checked() noexcept override { return Status::success(); } // radio_link.c owns the port

private:
    const RadioLink_t* mLink = nullptr;
};

// The FreeRTOS tick (1 kHz on the M4) as a Clock.  Radio service task only.
class FreeRtosClock final : public radio_control::Clock
{
public:
    [[nodiscard]] std::uint32_t now_ms() const noexcept override { return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS); }

    void sleep_ms(const std::uint32_t milliseconds) noexcept override
    {
        const TickType_t ticks = pdMS_TO_TICKS(milliseconds);
        vTaskDelay(((ticks == 0U) && (milliseconds != 0U)) ? 1U : ticks);
    }
};

UsbSerialLink civ_link;
FreeRtosClock civ_clock;
// One connection's control: the bound model's driver (one of the two
// optionals, bound pointing at it), and control, which refers to it, so it
// is made after it and dropped before it.
std::optional<IcomCiv> icom;
std::optional<YaesuFt817> yaesu;
Radio* bound = nullptr;
std::optional<ChannelControl> control;
// The radio's state for other tasks (the station's tuner): set after every
// operation here, so no other task touches the driver.
std::atomic<RadioState_t> published{eRadioStateDisconnected};

RadioStatus_t to_radio_status(const Status status) noexcept
{
    switch (status.code)
    {
    case StatusCode::ok:
        return eRadioOK;
    case StatusCode::busy:
        return eRadioBusy;
    case StatusCode::timeout:
        return eRadioTimeout;
    case StatusCode::invalid_argument:
        return eRadioInvalidArgument;
    case StatusCode::unavailable:
        return eRadioUnavailable;
    case StatusCode::invalid_configuration:
    case StatusCode::buffer_too_small:
    case StatusCode::io_error:
    case StatusCode::internal_error:
        return eRadioIOError;
    }

    return eRadioIOError;
}

RadioState_t to_radio_state(const RadioControlState state) noexcept
{
    switch (state)
    {
    case RadioControlState::disabled:
        return eRadioStateDisabled;
    case RadioControlState::disconnected:
        return eRadioStateDisconnected;
    case RadioControlState::preparing:
        return eRadioStatePreparing;
    case RadioControlState::transmitting:
        return eRadioStateTransmitting;
    case RadioControlState::restoring:
        return eRadioStateRestoring;
    case RadioControlState::receive:
        return eRadioStateReceive;
    case RadioControlState::fault:
        return eRadioStateFault;
    case RadioControlState::unknown:
        return eRadioStateUnknown;
    }

    return eRadioStateUnknown;
}

void publish() noexcept
{
    published.store((bound != nullptr) ? to_radio_state(bound->state()) : eRadioStateDisconnected, std::memory_order_release);
}

// One operation on the bound radio, then the state published.
template <typename Operation> Status with_control(Operation operation) noexcept
{
    if (!control)
    {
        return not_connected;
    }

    const Status status = operation(*bound, *control);
    publish();
    return status;
}

} // namespace

namespace radio::civ
{

radio_control::Status tune(const std::uint32_t hertz, const std::uint32_t park_hz) noexcept
{
    return with_control(
        [hertz, park_hz](Radio& radio, ChannelControl& steps) noexcept
        {
            // A scan with another park is ended first; a step outside a scan
            // starts one.  A preparation that fails is ended by the station's
            // end_scan when it gives the scan up.
            if (steps.scanning() && steps.park_hz() != park_hz)
            {
                if (const Status ended = steps.end_scan(false); !ended.is_ok())
                {
                    return ended;
                }
            }

            if (!steps.scanning())
            {
                if (const Status prepared = steps.prepare_scan(park_hz); !prepared.is_ok())
                {
                    return prepared;
                }

                if (park_hz != 0U && radio.capabilities().vfo_select)
                {
                    vRadioHostLog("radio: scan prepared: VFO B parked at %u Hz, split on, scanning on VFO A\r\n", static_cast<unsigned>(park_hz));
                }
                else if (park_hz != 0U)
                {
                    // A radio that only swaps VFOs (the FT-817): which one is A is not known.
                    vRadioHostLog("radio: scan prepared: the other VFO parked at %u Hz, split on, roles confirmed by frequency\r\n", static_cast<unsigned>(park_hz));
                }
                else
                {
                    vRadioHostLog("radio: scan prepared: simplex, no park\r\n");
                }
            }

            return steps.tune(hertz);
        });
}

radio_control::Status end_scan() noexcept
{
    return with_control(
        [](Radio&radio, ChannelControl& steps) noexcept
        {
            const bool scanning = steps.scanning();
            const Status ended = steps.end_scan(radio.state() == RadioControlState::unknown);

            if (scanning && ended.is_ok())
            {
                vRadioHostLog(radio.capabilities().vfo_select ? "radio: scan ended: split off, simplex on VFO A\r\n" : "radio: scan ended: split off, simplex\r\n");
            }

            return ended;
        });
}

radio_control::Status key(const std::uint32_t hertz) noexcept
{
    return with_control(
        [hertz](Radio&radio, ChannelControl& steps) noexcept
        {
            if (const Status prepared = steps.prepare_key(hertz); !prepared.is_ok())
            {
                return prepared;
            }

            return radio.key();
        });
}

radio_control::Status end_transmission() noexcept
{
    return with_control(
        [](Radio&radio, ChannelControl& steps) noexcept
        {
            const Status recovered = steps.recover_receive(radio.state() != RadioControlState::transmitting);
            return recovered.is_ok() ? steps.restore_scan_receive() : recovered;
        });
}

} // namespace radio::civ

namespace
{

void unbind() noexcept
{
    control.reset();
    bound = nullptr;
    icom.reset();
    yaesu.reset(); // its destructor's best-effort unkey still has the link
}

Status bind_icom(const RadioBindPlan_t& plan) noexcept
{
    icom.emplace(civ_link, civ_clock);
    radio_control::IcomCivConfiguration configuration{};
    configuration.enabled = true;
    configuration.port = {{'c', 'i', '-', 'v'}}; // names the endpoint only; radio_link.c opens it
    configuration.baud = plan.ulBaud;
    configuration.radio_address = plan.ucCivAddress;
    configuration.controller_address = controller_address;
    const Status configured = icom->configure(configuration);
    bound = &*icom;
    return configured;
}

Status bind_yaesu(const RadioBindPlan_t& plan) noexcept
{
    yaesu.emplace(civ_link, civ_clock);
    radio_control::Ft817Configuration configuration{};
    configuration.enabled = true;
    configuration.port = {{'c', 'a', 't'}}; // names the endpoint only; radio_link.c opens it
    configuration.baud = plan.ulBaud;
    configuration.audio_path = (plan.ucAudioPath == radio_select::audio_mic_jack) ? radio_control::Ft817AudioPath::mic_usb : radio_control::Ft817AudioPath::data_jack_dig;
    const Status configured = yaesu->configure(configuration);
    bound = &*yaesu;
    return configured;
}

} // namespace

extern "C" bool xRadioCivBind(const RadioLink_t* const pxLink, const RadioBindPlan_t* const pxPlan)
{
    unbind();
    civ_link.bind(pxLink);

    // A fresh driver before the port opens: only a choice the catalog does
    // not allow can refuse, and then the radio stays "not connected" rather
    // than half-bound.
    const Status configured = (pxPlan->eProtocol == eRadioProtocolYaesuCat) ? bind_yaesu(*pxPlan) : bind_icom(*pxPlan);

    if (!configured.is_ok())
    {
        unbind();
    }
    else
    {
        control.emplace(*bound, radio_control::ChannelControlConfiguration{.use_tuner = pxPlan->xUseTuner});
    }

    publish();
    return configured.is_ok();
}

extern "C" void vRadioCivLinkLost(void)
{
    unbind();
    publish();
}

extern "C" RadioStatus_t xRadioCivForceUnkey(void)
{
    if (!control)
    {
        return eRadioNotConnected;
    }

    return to_radio_status(with_control([](Radio&radio, ChannelControl& /*steps*/) noexcept { return radio.force_unkey(); }));
}

extern "C" RadioStatus_t xRadioCivReadFrequency(uint32_t* const pulHertz)
{
    if (!control)
    {
        return eRadioNotConnected;
    }

    std::uint64_t hertz = 0U;
    const Status status = with_control([&hertz](Radio&radio, ChannelControl& /*steps*/) noexcept { return radio.read_frequency(hertz); });

    if (status.is_ok() && hertz > std::numeric_limits<std::uint32_t>::max())
    {
        return eRadioIOError;
    }

    *pulHertz = static_cast<std::uint32_t>(hertz);
    return to_radio_status(status);
}

extern "C" bool xRadioCivTransmitExpired(void)
{
    return (bound != nullptr) && bound->transmit_expired();
}

extern "C" RadioStatus_t xRadioCivEndExpiredTransmission(void)
{
    if (!control)
    {
        return eRadioNotConnected;
    }

    // modem-terminal's transmit watch: receive recovered (forced when the
    // radio's state is not known), then the scan's receive arrangement back.
    return to_radio_status(with_control(
        [](Radio&radio, ChannelControl& steps) noexcept
        {
            const Status recovered = steps.recover_receive(radio.state() != RadioControlState::transmitting);
            return recovered.is_ok() ? steps.restore_scan_receive() : recovered;
        }));
}

extern "C" RadioState_t xRadioCivState(void)
{
    return published.load(std::memory_order_acquire);
}

extern "C" const char* pcRadioStatusText(const RadioStatus_t xStatus)
{
    switch (xStatus)
    {
    case eRadioOK:
        return "ok";
    case eRadioBusy:
        return "busy";
    case eRadioTimeout:
        return "timeout";
    case eRadioIOError:
        return "I/O error or read-back mismatch";
    case eRadioInvalidArgument:
        return "invalid argument";
    case eRadioUnavailable:
        return "radio did not confirm idle RX";
    case eRadioNotConnected:
        return "not connected";
    }

    return "?";
}

extern "C" const char* pcRadioStateText(const RadioState_t xState)
{
    switch (xState)
    {
    case eRadioStateDisabled:
        return "disabled";
    case eRadioStateDisconnected:
        return "disconnected";
    case eRadioStatePreparing:
        return "preparing";
    case eRadioStateTransmitting:
        return "TRANSMITTING";
    case eRadioStateRestoring:
        return "restoring";
    case eRadioStateReceive:
        return "receive";
    case eRadioStateFault:
        return "fault";
    case eRadioStateUnknown:
        return "UNKNOWN (inhibit TX)";
    }

    return "?";
}
