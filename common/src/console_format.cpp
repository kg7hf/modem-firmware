/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The printf subset for hal::console implementations (console_format.hpp).

#include "console_format.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace
{

constexpr std::string_view lower_digits = "0123456789abcdef";
constexpr std::string_view upper_digits = "0123456789ABCDEF";

// Appends to a bounded buffer; characters beyond the end are dropped.
class Output
{
public:
    explicit Output(std::span<char> buffer) noexcept : mBuffer(buffer) {}

    void put(const char character) noexcept
    {
        if (mLength < mBuffer.size())
        {
            mBuffer[mLength] = character;
            mLength++;
        }
    }

    void put_repeated(const char character, std::size_t count) noexcept
    {
        for (; count != 0U; count--)
        {
            put(character);
        }
    }

    [[nodiscard]] std::size_t length() const noexcept { return mLength; }

private:
    std::span<char> mBuffer;
    std::size_t mLength = 0;
};

struct Spec
{
    bool left_justify = false;
    bool zero_pad = false;
    std::size_t width = 0;
};

// Digits of value in base, most significant first; returns how many.
std::size_t to_digits(std::uint32_t value, const std::uint32_t base, const std::string_view digits, std::array<char, 11>& out) noexcept
{
    std::array<char, 11> reversed{};
    std::size_t count = 0;

    do
    {
        reversed[count] = digits[value % base];
        count++;
        value /= base;
    } while (value != 0U);

    for (std::size_t i = 0; i < count; i++)
    {
        out[i] = reversed[count - 1U - i];
    }

    return count;
}

void put_field(Output& output, const Spec& spec, const std::string_view sign, const std::string_view body) noexcept
{
    const std::size_t length = sign.size() + body.size();
    const std::size_t padding = (spec.width > length) ? (spec.width - length) : 0U;

    if (!spec.left_justify && !spec.zero_pad)
    {
        output.put_repeated(' ', padding);
    }

    for (const char character : sign)
    {
        output.put(character);
    }

    if (!spec.left_justify && spec.zero_pad)
    {
        output.put_repeated('0', padding);
    }

    for (const char character : body)
    {
        output.put(character);
    }

    if (spec.left_justify)
    {
        output.put_repeated(' ', padding);
    }
}

void put_unsigned(Output& output, const Spec& spec, const std::uint32_t value, const std::uint32_t base, const std::string_view digits) noexcept
{
    std::array<char, 11> text{};
    const std::size_t count = to_digits(value, base, digits, text);
    put_field(output, spec, {}, std::string_view(text.data(), count));
}

void put_signed(Output& output, const Spec& spec, const std::int32_t value) noexcept
{
    // The magnitude as unsigned: correct for INT32_MIN too.
    const std::uint32_t magnitude = (value < 0) ? (0U - static_cast<std::uint32_t>(value)) : static_cast<std::uint32_t>(value);
    std::array<char, 11> text{};
    const std::size_t count = to_digits(magnitude, 10U, lower_digits, text);
    put_field(output, spec, (value < 0) ? std::string_view("-") : std::string_view(), std::string_view(text.data(), count));
}

} // namespace

namespace console_format
{

std::size_t format(const std::span<char> buffer, const char* format, std::va_list arguments) noexcept
{
    Output output(buffer);

    while (*format != '\0')
    {
        if (*format != '%')
        {
            output.put(*format);
            format++;
            continue;
        }

        format++;
        Spec spec;

        for (;; format++)
        {
            if (*format == '-')
            {
                spec.left_justify = true;
            }
            else if (*format == '0')
            {
                spec.zero_pad = true;
            }
            else
            {
                break;
            }
        }

        while ((*format >= '0') && (*format <= '9'))
        {
            spec.width = (spec.width * 10U) + static_cast<std::size_t>(*format - '0');
            format++;
        }

        while ((*format == 'l') || (*format == 'z') || (*format == 'h'))
        {
            format++;
        }

        const char conversion = *format;

        if (conversion == '\0')
        {
            break;
        }

        format++;

        switch (conversion)
        {
        case 'c':
        {
            const char character = static_cast<char>(va_arg(arguments, int));
            put_field(output, spec, {}, std::string_view(&character, 1U));
            break;
        }

        case 's':
        {
            const char* const text = va_arg(arguments, const char*);
            put_field(output, spec, {}, (text != nullptr) ? std::string_view(text) : std::string_view("(null)"));
            break;
        }

        case 'd':
        case 'i':
            put_signed(output, spec, va_arg(arguments, std::int32_t));
            break;

        case 'u':
            put_unsigned(output, spec, va_arg(arguments, std::uint32_t), 10U, lower_digits);
            break;

        case 'x':
            put_unsigned(output, spec, va_arg(arguments, std::uint32_t), 16U, lower_digits);
            break;

        case 'X':
            put_unsigned(output, spec, va_arg(arguments, std::uint32_t), 16U, upper_digits);
            break;

        case 'p':
            put_unsigned(output, spec, static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(va_arg(arguments, void*))), 16U, lower_digits);
            break;

        case '%':
            output.put('%');
            break;

        default:
            output.put('?');
            break;
        }
    }

    return output.length();
}

} // namespace console_format
