/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// The image's supervised services, for the roles.
//
// Every image runs one os-frameworks BasicWatchdog (image_main.cpp).  A role
// hands each of its services to it from its start() with add_service(); main()
// then prepares the supervisor with every service's configuration, binds and
// registers each, and starts them, all before the scheduler runs.  The
// watchdog is fed only while every required service stays healthy.
//
// A service is an os-frameworks task (AsyncTask) built on image::supervisor()
// with its own StaticTaskStorage, both with static storage duration.  Task IDs
// are the image's to give out: 1 is the image's own service.

#pragma once

#include <cstddef>

#include <osfw/freertos/task_storage.hpp>
#include <osfw/supervision.hpp>
#include <osfw/task.hpp>
#include <osfw/task_config.hpp>

namespace image
{

// The most services an image holds, its own included.
inline constexpr std::size_t max_services = 6;

// The supervisor every service of this image is built on.
[[nodiscard]] osfw::ISupervisor& supervisor() noexcept;

namespace detail
{

using BindFunction = osfw::Result<void> (*)(void* storage, const osfw::TaskConfig& config) noexcept;

void add_service(const osfw::TaskConfig& config, osfw::TaskCore& task, void* storage, BindFunction bind) noexcept;

} // namespace detail

// Supervise task, which runs on storage, with config.  Call before the
// scheduler starts (from a role's start()).  A table that is full, or a
// service the supervisor refuses, is reported on the console; the supervisor
// then records a boot fault and the watchdog resets the core.
template <class T, std::size_t StackBytes, std::size_t QueueDepth>
void add_service(const osfw::TaskConfig& config, osfw::AsyncTask<T>& task, osfw::freertos::StaticTaskStorage<T, StackBytes, QueueDepth>& storage) noexcept
{
    detail::add_service(config, task, &storage,
                        [](void* bound, const osfw::TaskConfig& entry) noexcept { return static_cast<osfw::freertos::StaticTaskStorage<T, StackBytes, QueueDepth>*>(bound)->bind(entry); });
}

} // namespace image
