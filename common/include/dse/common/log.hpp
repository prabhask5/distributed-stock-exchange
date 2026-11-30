#pragma once

#include <string_view>

#include <quill/LogMacros.h>
#include <quill/Logger.h>

#include "dse/common/config.hpp"

/// Asynchronous logging (quill): a log statement only enqueues; a backend
/// thread formats and writes to standard output. Use the quill macros with
/// the process logger: `LOG_INFO(dse::log::logger(), "listening on {}", port)`.
namespace dse::log {

/// Starts the backend thread and creates the process logger. Call once,
/// before any other thread exists and before the first log statement.
void start(std::string_view component, LogLevel level);

/// Writes out everything queued and stops the backend thread.
void stop();

/// The process logger; null before `start`.
[[nodiscard]] quill::Logger* logger() noexcept;

}  // namespace dse::log
