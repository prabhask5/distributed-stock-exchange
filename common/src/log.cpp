#include "dse/common/log.hpp"

#include <ctime>

#include <chrono>
#include <string>

#include <quill/Backend.h>
#include <quill/Frontend.h>
#include <quill/sinks/ConsoleSink.h>

namespace dse::log {

namespace {

quill::Logger* g_logger = nullptr;  // set once, in start()

quill::LogLevel to_quill(LogLevel level) {
  switch (level) {
    case LogLevel::trace:
      return quill::LogLevel::TraceL1;
    case LogLevel::debug:
      return quill::LogLevel::Debug;
    case LogLevel::info:
      return quill::LogLevel::Info;
    case LogLevel::warn:
      return quill::LogLevel::Warning;
    case LogLevel::error:
      return quill::LogLevel::Error;
  }
  return quill::LogLevel::Info;
}

}  // namespace

/// How long the thread that writes the log sleeps when there is nothing to write.
constexpr std::chrono::milliseconds kBackendSleep{25};

void start(std::string_view component, LogLevel level) {
  // The C library reads the time zone the first time a thread converts a
  // time, and keeps it in memory it replaces later. Done here, before any
  // other thread exists, that first reading is not the backend thread's to
  // make while another thread asks for the local time.
  tzset();
  // Quill's thread looks for messages every 100 microseconds unless told
  // otherwise: 6 % of a processor for a service with nothing to say. Messages
  // are written at most this much later; `stop` writes what is left.
  quill::BackendOptions options;
  options.sleep_duration = kBackendSleep;
  quill::Backend::start(options);
  g_logger = quill::Frontend::create_or_get_logger(
      std::string(component), quill::Frontend::create_or_get_sink<quill::ConsoleSink>("console"),
      quill::PatternFormatterOptions{"%(time) %(log_level) %(logger): %(message)",
                                     "%Y-%m-%dT%H:%M:%S.%QmsZ", quill::Timezone::GmtTime});
  g_logger->set_log_level(to_quill(level));
}

void stop() { quill::Backend::stop(); }

quill::Logger* logger() noexcept { return g_logger; }

}  // namespace dse::log
