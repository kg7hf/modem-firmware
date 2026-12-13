/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// hal::storage on an SD card, for any board that has one, over the portable
// SD card driver (storage/sd_card.h, common/src/sd_card.c) and the chip's SD
// host (storage/sd_host.h):
//
//   STM32MP157D-DK1   SDMMC1  platform/stm32mp15/ca7/src/sd_host_sdmmc.c
//   MIMXRT1170-EVK    uSDHC1  platform/imxrt1170/src/sd_host_usdhc.c
//
// The region the settings stores (services/ale_station) use is either
//
//   a file, "modem-settings.bin" (64 KiB) at the root of the card's FAT or
//   exFAT volume (FatFs, third_party/fatfs, common/src/fatfs/), created on
//   first use as one contiguous run of clusters. Its blocks are then read
//   and written directly, as a raw region: a save never changes the
//   filesystem's tables, so the stores' two-slot commit stays atomic. Built
//   where the image defines STORAGE_SD_FATFS=1. Or
//
//   the GPT partition named "config" (the DK1's boot card,
//   boot/stm32mp15/tools/make_sdcard.py), when the card has no FAT volume
//   (or the image no FatFs).
//
// The first time the file is created on a card that also has a "config"
// partition, the partition's contents are copied into it, so the saved
// settings carry over.
//
// Also the driver's time base for the firmware images: hal::time, and waits
// of a millisecond or more sleep once the scheduler runs.

#include "hal/storage.hpp"

#include <algorithm>
#include <array>

#include "FreeRTOS.h"
#include "task.h"

#include "hal/console.hpp"
#include "hal/time.hpp"

extern "C"
{
#include "storage/sd_card.h"

#if STORAGE_SD_FATFS
#include "ff.h"

void vFatfsDiskReady(std::uint32_t blocks);
#endif

std::uint64_t ullClockNowUs(void)
{
    return hal::time::now_us();
}

// The card's set-up waits hundreds of milliseconds in 10 ms steps; spinning
// through them would starve every lower-priority task (and the watchdog).
void vClockDelayUs(const std::uint32_t microseconds)
{
    if (microseconds >= 1'000U && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
    {
        vTaskDelay(static_cast<TickType_t>(((microseconds + 999U) / 1'000U * configTICK_RATE_HZ + 999U) / 1'000U));
        return;
    }

    const std::uint64_t end = hal::time::now_us() + microseconds;

    while (hal::time::now_us() < end)
    {
    }
}
}

namespace hal::storage
{

namespace
{

constexpr std::array<char, 6> partition_name{'c', 'o', 'n', 'f', 'i', 'g'};
constexpr std::uint32_t gpt_header_lba = 1;
constexpr std::uint32_t max_entries = 128;
constexpr std::uint32_t entry_bytes = 128;

std::uint32_t first_lba = 0;
std::uint32_t region_blocks = 0;

KeepAlive alive_callback = nullptr;
void* alive_context = nullptr;

// Between the steps of a long open (open()'s keep_alive).
void keep_alive() noexcept
{
    if (alive_callback != nullptr)
    {
        alive_callback(alive_context);
    }
}

struct Region
{
    std::uint32_t first = 0;
    std::uint32_t blocks = 0;
};

std::uint32_t get32(const std::uint8_t* const at) noexcept
{
    return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8U) | (static_cast<std::uint32_t>(at[2]) << 16U) | (static_cast<std::uint32_t>(at[3]) << 24U);
}

// The UTF-16LE GPT name is exactly "config".
bool named_config(const std::uint8_t* const name) noexcept
{
    for (std::size_t i = 0; i < 36U; ++i)
    {
        const char expected = (i < partition_name.size()) ? partition_name[i] : '\0';

        if (name[2U * i] != static_cast<std::uint8_t>(expected) || name[(2U * i) + 1U] != 0U)
        {
            return false;
        }

        if (expected == '\0')
        {
            return true;
        }
    }

    return false;
}

// The GPT partition "config", if the card has a GPT with one.
Region find_config_partition(const std::uint32_t card_blocks) noexcept
{
    std::array<std::uint8_t, block_bytes> block{};

    if (lSDReadBlock(gpt_header_lba, block.data()) != 0 || !std::equal(block.begin(), block.begin() + 8, "EFI PART") || get32(&block[84]) != entry_bytes)
    {
        return {};
    }

    const std::uint32_t entries_lba = get32(&block[72]); // the low word: the entries sit near the start
    const std::uint32_t entries = std::min(get32(&block[80]), max_entries);

    for (std::uint32_t i = 0; i < entries; ++i)
    {
        if (i % (block_bytes / entry_bytes) == 0U && lSDReadBlock(entries_lba + (i / (block_bytes / entry_bytes)), block.data()) != 0)
        {
            return {};
        }

        const std::uint8_t* const entry = &block[(i % (block_bytes / entry_bytes)) * entry_bytes];
        const std::uint32_t first = get32(entry + 32);
        const std::uint32_t last = get32(entry + 40);

        if (named_config(entry + 56) && get32(entry + 36) == 0U && get32(entry + 44) == 0U && last >= first && last < card_blocks)
        {
            return {first, last - first + 1U};
        }
    }

    return {};
}

#if STORAGE_SD_FATFS

constexpr const char* settings_file = "modem-settings.bin";
constexpr const char* new_settings_file = "modem-settings.new"; // while it is made
constexpr FSIZE_t settings_bytes = 64U * 1024U;
constexpr std::uint32_t copy_blocks_per_pause = 4U; // a pause (and keep_alive) well inside 100 ms

// With the large buffers (not zeroed: f_mount and f_open set them up).
[[gnu::section(".bss.large.fatfs_volume")]] FATFS volume;
[[gnu::section(".bss.large.fatfs_file")]] FIL file;

const char* volume_kind() noexcept
{
    return (volume.fs_type == FS_EXFAT) ? "exFAT" : "FAT";
}

// The open file's blocks, if it is one contiguous run of settings_bytes
// (every cluster follows the first); empty otherwise.
Region contiguous_region() noexcept
{
    const DWORD cluster_bytes = static_cast<DWORD>(volume.csize) * block_bytes;
    const DWORD first_cluster = file.obj.sclust;
    bool contiguous = f_size(&file) == settings_bytes && first_cluster >= 2U;

    for (DWORD k = 0; contiguous && static_cast<FSIZE_t>(k) * cluster_bytes < settings_bytes; ++k)
    {
        contiguous = f_lseek(&file, (static_cast<FSIZE_t>(k) * cluster_bytes) + 1U) == FR_OK && file.clust == first_cluster + k;
    }

    if (!contiguous)
    {
        return {};
    }

    return {static_cast<std::uint32_t>(volume.database + (static_cast<LBA_t>(first_cluster - 2U) * volume.csize)), static_cast<std::uint32_t>(settings_bytes / block_bytes)};
}

// Copy what the GPT partition holds into the new file's region, pausing
// every few blocks: the copy takes a second or more, and spinning through it
// would starve the lower-priority tasks; the caller is kept alive too.
void carry_over(const Region from, const Region to) noexcept
{
    std::array<std::uint8_t, block_bytes> block{};
    const std::uint32_t blocks = std::min(from.blocks, to.blocks);

    for (std::uint32_t i = 0; i < blocks; ++i)
    {
        if (lSDReadBlock(from.first + i, block.data()) != 0 || lSDWriteBlock(to.first + i, block.data()) != 0)
        {
            console::write("storage: copying the \"config\" partition into the settings file failed; it starts empty\r\n");
            return;
        }

        if (i % copy_blocks_per_pause == copy_blocks_per_pause - 1U)
        {
            keep_alive();

            if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
            {
                vTaskDelay(1);
            }
        }
    }

    console::print("storage: the \"config\" partition's %u blocks copied into the settings file\r\n", static_cast<unsigned>(blocks));
}

// Make the settings file: under a temporary name, contiguous, filled from
// the GPT partition if there is one, then renamed. A reset part-way leaves
// only the temporary file, which the next attempt removes and starts again.
Region make_settings_file(const Region partition) noexcept
{
    static_cast<void>(f_unlink(new_settings_file));
    keep_alive();
    FRESULT result = f_open(&file, new_settings_file, FA_READ | FA_WRITE | FA_CREATE_NEW);

    if (result == FR_OK)
    {
        result = f_expand(&file, settings_bytes, 1);
    }

    keep_alive();
    const Region region = (result == FR_OK) ? contiguous_region() : Region{};
    static_cast<void>(f_close(&file));
    keep_alive();

    if (region.blocks == 0U)
    {
        console::print("storage: %s could not be made on the SD card's %s volume (FatFs %u)\r\n", settings_file, volume_kind(), static_cast<unsigned>(result));
        static_cast<void>(f_unlink(new_settings_file));
        return {};
    }

    if (partition.blocks != 0U)
    {
        carry_over(partition, region);
    }

    if (result = f_rename(new_settings_file, settings_file); result != FR_OK)
    {
        console::print("storage: %s could not be renamed into place (FatFs %u)\r\n", new_settings_file, static_cast<unsigned>(result));
        return {};
    }

    console::print("storage: settings in %s on the SD card's %s volume (created)\r\n", settings_file, volume_kind());
    return region;
}

// The settings file on the card's FAT or exFAT volume, made on first use.
// Empty if the card has no volume or the file cannot be used.
Region find_settings_file(const std::uint32_t card_blocks, const Region partition) noexcept
{
    vFatfsDiskReady(card_blocks);

    if (f_mount(&volume, "", 1) != FR_OK)
    {
        return {};
    }

    keep_alive();

    const FRESULT result = f_open(&file, settings_file, FA_READ | FA_WRITE | FA_OPEN_EXISTING);

    if (result == FR_NO_FILE)
    {
        return make_settings_file(partition);
    }

    if (result != FR_OK)
    {
        console::print("storage: %s could not be opened (FatFs %u)\r\n", settings_file, static_cast<unsigned>(result));
        return {};
    }

    const Region region = contiguous_region();
    static_cast<void>(f_close(&file));

    if (region.blocks == 0U)
    {
        console::print("storage: %s is not one contiguous %u KiB run; delete it and the board makes a new one\r\n", settings_file,
                       static_cast<unsigned>(settings_bytes / 1024U));
        return {};
    }

    console::print("storage: settings in %s on the SD card's %s volume (found)\r\n", settings_file, volume_kind());
    return region;
}

#endif

} // namespace

std::uint32_t open(const KeepAlive keep_alive_callback, void* const context) noexcept
{
    SDCardInfo_t card{};

    region_blocks = 0;
    alive_callback = keep_alive_callback;
    alive_context = context;

    if (const std::int32_t result = lSDInit(&card); result != 0)
    {
        console::print("storage: no SD card (%d)\r\n", static_cast<int>(result));
        return 0;
    }

    keep_alive();
    const Region partition = find_config_partition(card.ulBlockCount);
    Region region{};

#if STORAGE_SD_FATFS
    region = find_settings_file(card.ulBlockCount, partition);
#endif

    if (region.blocks == 0U && partition.blocks != 0U)
    {
        region = partition;
        console::write("storage: settings in the SD card's \"config\" partition\r\n");
    }

    if (region.blocks == 0U)
    {
        console::print("storage: the SD card (%u MB) has neither a FAT/exFAT volume nor a \"config\" partition\r\n",
                       static_cast<unsigned>(card.ulBlockCount / 2048U));
        return 0;
    }

    alive_callback = nullptr;
    first_lba = region.first;
    region_blocks = region.blocks;
    return region_blocks;
}

bool read(const std::uint32_t block, const std::span<std::uint8_t, block_bytes> data) noexcept
{
    return block < region_blocks && lSDReadBlock(first_lba + block, data.data()) == 0;
}

bool write(const std::uint32_t block, const std::span<const std::uint8_t, block_bytes> data) noexcept
{
    return block < region_blocks && lSDWriteBlock(first_lba + block, data.data()) == 0;
}

} // namespace hal::storage
