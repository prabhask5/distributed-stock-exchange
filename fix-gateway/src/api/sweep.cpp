#include "dse/gateway/api/sweep.hpp"

#include <list>
#include <optional>
#include <utility>

namespace dse::gateway::api {

struct SessionSweep::State {
  /// One account being swept: what `Sessions` tells its session.
  struct Job final : SessionSink {
    void ready() override { is_ready = true; }
    void report(const wire::ExecutionReport& report) override {
      // The one request this session makes is numbered 1.
      if (report.client_order_id() != kRequest) {
        return;
      }
      if (report.exec_type() == wire::ExecType::MASS_CANCEL_DONE) {
        outcome = true;
      } else if (report.exec_type() == wire::ExecType::CANCEL_REJECTED) {
        outcome = false;
      }
    }
    void ended(EndReason /*reason*/) override {
      open = false;
      outcome = outcome.value_or(false);
    }

    static constexpr std::uint64_t kRequest = 1;
    std::uint64_t account_id = 0;
    SessionId session = 0;
    std::function<void(bool)> done;
    std::int64_t deadline = 0;
    bool is_ready = false;
    bool asked = false;
    /// The session is open at `Sessions`.
    bool open = false;
    /// How it ended, once it has.
    std::optional<bool> outcome;
  };

  State(Sessions& given, std::int64_t wait) : sessions(&given), patience(wait) {}

  /// Moves every sweep on as far as it can go now. Never from within a call of `Sessions`.
  void step() {
    for (auto job = jobs.begin(); job != jobs.end();) {
      if (!job->outcome && job->is_ready && !job->asked) {
        job->asked = true;
        wire::OrderMassCancel all;
        all.client_order_id(Job::kRequest);
        all.scope(wire::MassCancelScope::ALL_ORDERS);
        sessions->mass_cancel(job->session, all, now);
      }
      if (!job->outcome && now >= job->deadline) {
        job->outcome = false;
      }
      if (!job->outcome) {
        ++job;
        continue;
      }
      if (job->open) {
        job->open = false;
        sessions->close(job->session, now);
      }
      const std::function<void(bool)> done = std::move(job->done);
      const bool cancelled = job->outcome.value_or(false);
      job = jobs.erase(job);
      done(cancelled);
    }
  }

  Sessions* sessions;
  std::int64_t patience;
  std::int64_t now = 0;
  /// A list: `Sessions` keeps the address of each.
  std::list<Job> jobs;
};

SessionSweep::SessionSweep(Sessions& sessions, std::int64_t patience)
    : state_(std::make_unique<State>(sessions, patience)) {}

SessionSweep::~SessionSweep() {
  for (State::Job& job : state_->jobs) {
    if (job.open) {
      state_->sessions->close(job.session, state_->now);
    }
  }
}

void SessionSweep::cancel_all(std::uint64_t account_id, std::function<void(bool)> done) {
  State& state = *state_;
  State::Job& job = state.jobs.emplace_back();
  job.account_id = account_id;
  job.done = std::move(done);
  job.deadline = state.now + state.patience;
  job.open = true;
  // As a web session: its orders stay when it goes, unless they are cancelled, which is
  // what it is here to do.
  job.session = state.sessions->open(
      {.account_id = account_id, .kind = SessionKind::web, .cancel_on_disconnect = false}, job,
      state.now);
}

void SessionSweep::tick(std::int64_t now) {
  state_->now = now;
  state_->step();
}

std::size_t SessionSweep::waiting() const noexcept { return state_->jobs.size(); }

}  // namespace dse::gateway::api
