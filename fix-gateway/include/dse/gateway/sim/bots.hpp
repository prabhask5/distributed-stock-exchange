#pragma once

// The simulator in a gateway (§ Simulator, `DSE_SIM=on`): its bots are accounts of their own,
// made by the data service, and trade through the gateway's sessions like anyone, under the
// same risk checks and rules, with a rate tier of their own. What the bots see is the
// gateway's books: what anyone on the terminal sees.
//
// Driven from the gateway's one thread: `tick` every turn, `on_reply` with every answer of
// the data service. It goes through three steps, and back to the first if a session ends:
// the bots' accounts are asked for, their sessions opened, and then the market made.

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "dse/gateway/books.hpp"
#include "dse/gateway/sessions.hpp"
#include "dse/gateway/sim/simulator.hpp"
#include "dse/wire/news.hpp"
#include "dse/wire/ref.hpp"
#include "dse/wire/rpc.hpp"

namespace dse::gateway::sim {

/// Sends a request to the data service; returns the correlation id its answer will carry.
using Ask = std::function<std::uint64_t(wire::ServiceRequest)>;

/// What the simulated world has to say: a headline that is to be out (the data service lets it out,
/// and every gateway hears of it, this one too), and what a trader says of a trade.
struct Voice {
  std::function<void(const wire::Headline&)> headline;
  std::function<void(const wire::Said&)> said;
  /// Several of them ran for the same thing.
  std::function<void(const wire::RaceRun&)> raced;
  /// How a company's lead market maker keeps to its duties.
  std::function<void(const wire::Quoting&)> quoting;
};

class Bots {
 public:
  Bots(Sessions& sessions, Ask ask, Options options, Voice voice = {});
  Bots(const Bots&) = delete;
  Bots& operator=(const Bots&) = delete;
  Bots(Bots&&) = delete;
  Bots& operator=(Bots&&) = delete;
  ~Bots();

  /// A turn of the gateway: what the market shows now, and the time.
  void tick(std::int64_t now, const Books& books, const std::vector<wire::Instrument>& instruments,
            const std::vector<wire::Market>& markets);
  /// An answer of the data service; true when it was the bots'.
  bool on_reply(const wire::ServiceReply& reply, std::int64_t now);

  /// A headline is out: the traders hear of it when everybody does.
  void heard(const wire::Headline& headline);
  /// The firm behind a bot is called so now.
  void named(std::string_view bot, std::string_view name);
  /// What is to be known of a company beside its listing.
  void told(const wire::Company& company);

  /// Whether the market is being made: every bot's session is ready.
  [[nodiscard]] bool running() const noexcept;
  /// The bots' orders that are open or on their way.
  [[nodiscard]] std::size_t working() const noexcept;
  /// The requests about them that a report may still name: each order's last, and what is on its
  /// way. For tests.
  [[nodiscard]] std::size_t remembered() const noexcept;
  /// The bots' accounts, once the data service has said: for tests.
  [[nodiscard]] std::vector<std::uint64_t> accounts() const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway::sim
