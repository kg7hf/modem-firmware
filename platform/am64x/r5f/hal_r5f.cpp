/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The hal (common/include/hal) on an AM64x R5F image.
//
//   console    MAIN_UART0 (J11's Standard port), polled, 115200 8N1
//   time       the GTC (its rate from TI-SCI)
//   system     the chip report, reset cause from MCU_CTRL_MMR0 RST_SRC
//              (latched and cleared in init(): its bits stick until written)
//   cache      clean by line (Cortex-R5 DCCMVAC)
//   watchdog   RTI8 through ESM0 to a MAIN warm reset (watchdog_rti.cpp)
//   cores      starts the M4F and relays its log (m4f_start.cpp)
//   led        LD11 (red, beside USER LED2) on MCU_GPIO0_5, pad MCU_SPI1_CS0;
//              the boot core's run light (common/src/image_main.cpp)

#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "console_format.hpp"
#include "gtc.hpp"
#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/led.hpp"
#include "hal/system.hpp"
#include "hal/time.hpp"
#include "registers.hpp"
#include "ti_sci.hpp"

namespace
{

using selftest::reg;

constexpr std::uintptr_t uart0 = 0x0280'0000U;
constexpr std::uintptr_t uart_thr = uart0 + 0x00U;
constexpr std::uintptr_t uart_ier_dlh = uart0 + 0x04U;
constexpr std::uintptr_t uart_fcr = uart0 + 0x08U;
constexpr std::uintptr_t uart_lcr = uart0 + 0x0CU;
constexpr std::uintptr_t uart_lsr = uart0 + 0x14U;
constexpr std::uintptr_t uart_mdr1 = uart0 + 0x20U;
constexpr std::uint32_t lsr_tx_empty = 1U << 5U;

constexpr std::uintptr_t jtagid = 0x4300'0014U;
constexpr std::uintptr_t jtag_user_id = 0x4300'0018U;
constexpr std::uintptr_t mcu_rst_src = 0x0451'8178U;  // W1TC: bits stay until written
constexpr std::uintptr_t mcu_partition6_kick = 0x0451'9008U;
constexpr std::uint32_t rst_src_main_esm = 1U << 30U;   // MAIN ESM error: R5FSS0-0's watchdog
constexpr std::uint32_t rst_src_mcu_esm = 1U << 31U;    // MCU ESM error: the M4F's watchdog

// LD11: MCU_GPIO0 bank 0 bit 5 (TI's PROC100E2 schematic, net TEST_LED2;
// the SDK's gpio_led_blink example for the SK uses the same pad).
constexpr std::uint32_t device_mcu_gpio0 = 79U;          // TISCI_DEV_MCU_GPIO0
constexpr std::uintptr_t mcu_pad_partition1_kick = 0x0408'5008U;
constexpr std::uintptr_t pad_led = 0x0408'4014U;          // MCU_PADCONFIG5, MCU_SPI1_CS0, ball A7
constexpr std::uint32_t pad_gpio_with_receiver = 0x0005'0007U; // mode 7, pull disabled, input enabled
constexpr std::uintptr_t mcu_gpio0 = 0x0420'1000U;
constexpr std::uintptr_t gpio_dir01 = mcu_gpio0 + 0x10U;  // 1 = input
constexpr std::uintptr_t gpio_out_data01 = mcu_gpio0 + 0x14U;
constexpr std::uintptr_t gpio_set_data01 = mcu_gpio0 + 0x18U;
constexpr std::uintptr_t gpio_clr_data01 = mcu_gpio0 + 0x1CU;
constexpr std::uint32_t led_bit = 1U << 5U;
bool led_ready = false;

std::uint32_t reset_source = 0U; // RST_SRC as init() found it

std::uint64_t gtc_hz = 225'000'000U; // replaced by TI-SCI's answer in init()
std::uint32_t core_hz = 800'000'000U;

void uart_init() noexcept
{
    reg(uart_mdr1) = 7U;
    reg(uart_lcr) = 0x83U;
    reg(uart_thr) = 26U; // 48 MHz / (16 * 26): 115385 baud
    reg(uart_ier_dlh) = 0U;
    reg(uart_lcr) = 0x03U;
    reg(uart_ier_dlh) = 0U;
    reg(uart_fcr) = 0x07U;
    reg(uart_mdr1) = 0U;
}

void put(const char c) noexcept
{
    while ((reg(uart_lsr) & lsr_tx_empty) == 0U)
    {
    }

    reg(uart_thr) = static_cast<std::uint8_t>(c);
}

} // namespace

namespace hal::console
{

void write(const std::string_view text) noexcept
{
    for (const char c : text)
    {
        put(c);
    }
}

void vprint(const char* const format, std::va_list arguments) noexcept
{
    std::array<char, 256> buffer{};
    const std::size_t length = console_format::format(buffer, format, arguments);
    write({buffer.data(), length});
}

void print(const char* const format, ...) noexcept
{
    std::va_list arguments;
    va_start(arguments, format);
    vprint(format, arguments);
    va_end(arguments);
}

} // namespace hal::console

namespace hal::cache
{

void clean(const void* const address, const std::size_t bytes) noexcept
{
    constexpr std::uintptr_t line = 32U;
    const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(address) & ~(line - 1U);
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(address) + bytes;

    for (std::uintptr_t a = start; a < end; a += line)
    {
        asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(a) : "memory"); // DCCMVAC
    }

    asm volatile("dsb" : : : "memory");
}

} // namespace hal::cache

namespace hal::system
{

void init() noexcept
{
    uart_init();

    // Latch and clear the reset source, so the next boot reads only the
    // reset that caused it.
    reset_source = reg(mcu_rst_src);
    selftest::unlock_partition(mcu_partition6_kick);
    reg(mcu_rst_src) = reset_source;

    gtc::start();
    gtc_hz = ti_sci::get_freq(ti_sci::gtc).value_or(gtc_hz);
    core_hz = static_cast<std::uint32_t>(ti_sci::get_freq(ti_sci::r5f0_0).value_or(core_hz));

    // The run light. Done before the M4F starts: it unlocks the same pad
    // partition for its PC link, and neither core locks it again.
    if (ti_sci::set_device(device_mcu_gpio0, ti_sci::DeviceState::on))
    {
        selftest::unlock_partition(mcu_pad_partition1_kick);
        reg(pad_led) = pad_gpio_with_receiver;
        reg(gpio_clr_data01) = led_bit;
        reg(gpio_dir01) = reg(gpio_dir01) & ~led_bit;
        led_ready = true;
    }
}

void print_banner(const std::string_view title) noexcept
{
    std::uint32_t midr = 0;
    asm volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(midr));
    hal::console::write("\r\n");
    hal::console::write(title);
    hal::console::write("\r\n");
    hal::console::print("  CPU     R5FSS0-0, MIDR 0x%08x, %u MHz\r\n", static_cast<unsigned>(midr), static_cast<unsigned>(core_hz / 1'000'000U));
    hal::console::print("  Chip    JTAGID 0x%08x, JTAG_USER_ID 0x%08x\r\n", static_cast<unsigned>(reg(jtagid)), static_cast<unsigned>(reg(jtag_user_id)));
}

std::uint32_t core_clock_hz() noexcept
{
    return core_hz;
}

UniqueId unique_id() noexcept
{
    // Not unique: the part's identity words (no die ID read yet).
    return {reg(jtagid), reg(jtag_user_id), 0U};
}

std::uint64_t boot_id() noexcept
{
    return gtc::count();
}

ResetCause reset_cause() noexcept
{
    const std::uint32_t source = reset_source;

    if (source == 0U)
    {
        return ResetCause::power_on;
    }

    // RTI8 through ESM0 (watchdog_rti.cpp), MCU_RTI0 through MCU_ESM0
    // (m4f/watchdog_mcu_rti.cpp)
    if ((source & (rst_src_main_esm | rst_src_mcu_esm)) != 0U)
    {
        return ResetCause::watchdog;
    }

    if ((source & 0x0000'0005U) != 0U) // MCU reset pin, MAIN reset request
    {
        return ResetCause::reset_pin;
    }

    if ((source & 0x0331'0000U) != 0U) // the software warm and power-on resets
    {
        return ResetCause::software;
    }

    return ResetCause::other;
}

} // namespace hal::system

namespace hal::time
{

std::uint64_t now_us() noexcept
{
    const std::uint64_t ticks = gtc::count();
    return (ticks / gtc_hz) * 1'000'000U + (ticks % gtc_hz) * 1'000'000U / gtc_hz;
}

} // namespace hal::time

namespace hal::led
{

void set(const bool on) noexcept
{
    if (led_ready)
    {
        reg(on ? gpio_set_data01 : gpio_clr_data01) = led_bit;
    }
}

void toggle() noexcept
{
    if (led_ready)
    {
        set((reg(gpio_out_data01) & led_bit) == 0U);
    }
}

} // namespace hal::led

// An exception other than IRQ and SVC (startup_r5f.S): say which and where.
extern "C" [[noreturn]] void r5f_fault(const unsigned kind, const std::uint32_t address) noexcept
{
    static constexpr std::array<const char*, 7> names{"?", "undefined instruction", "SVC", "prefetch abort", "data abort", "IRQ", "FIQ"};
    hal::console::print("\r\n*** FAULT %s at 0x%08x ***\r\n", names[kind < names.size() ? kind : 0U], static_cast<unsigned>(address));

    for (;;)
    {
        asm volatile("wfi");
    }
}
