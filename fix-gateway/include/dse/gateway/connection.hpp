#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "dse/dds/participant.hpp"
#include "dse/gateway/books.hpp"
#include "dse/gateway/sessions.hpp"
#include "dse/wire/firms.hpp"
#include "dse/wire/news.hpp"
#include "dse/wire/ref.hpp"

/// The gateway's sessions on DDS (§ Messaging and § Gateway): orders out to the
/// engines, their reports back, the data service asked and heard, and what
/// is known of every symbol kept up to date.
namespace dse::gateway {

struct ConnectionOptions {
  SessionsOptions sessions;
  /// The data service shard this gateway asks.
  std::uint32_t shard = 0;
};

/// Where the answers go to what `Connection::ask` asked.
class Replies {
 public:
  Replies() = default;
  Replies(const Replies&) = delete;
  Replies& operator=(const Replies&) = delete;
  Replies(Replies&&) = delete;
  Replies& operator=(Replies&&) = delete;
  virtual ~Replies() = default;

  virtual void on_reply(const wire::ServiceReply& reply, std::int64_t now) = 0;
};

/// Who is told what the data service says of the simulated traders (§ Data service, "The firms").
class FirmEvents {
 public:
  FirmEvents() = default;
  FirmEvents(const FirmEvents&) = delete;
  FirmEvents& operator=(const FirmEvents&) = delete;
  FirmEvents(FirmEvents&&) = delete;
  FirmEvents& operator=(FirmEvents&&) = delete;
  virtual ~FirmEvents() = default;

  virtual void figures(const wire::FirmFigures& figures) = 0;
  virtual void results(const wire::ResultChunk& chunk) = 0;
  virtual void traded(const wire::FloorSecond& second) = 0;
};

/// Who is told what happens in the world of the exchange (§ News).
class WorldEvents {
 public:
  WorldEvents() = default;
  WorldEvents(const WorldEvents&) = delete;
  WorldEvents& operator=(const WorldEvents&) = delete;
  WorldEvents(WorldEvents&&) = delete;
  WorldEvents& operator=(WorldEvents&&) = delete;
  virtual ~WorldEvents() = default;

  virtual void headline(const wire::Headline& headline) = 0;
  virtual void said(const wire::Said& said) = 0;
  virtual void company(const wire::Company& company) = 0;
  virtual void record(const wire::RecordSet& record) = 0;
  virtual void day(const wire::DayReport& day) = 0;
  virtual void whole_pause(const wire::WholePause& pause) = 0;
  virtual void fortune(const wire::Fortune& fortune) = 0;
  virtual void exchange_days(const wire::ExchangeDays& days) = 0;
  virtual void margin_call(const wire::MarginCall& call) = 0;
  virtual void race(const wire::RaceRun& race) = 0;
  virtual void quoting(const wire::Quoting& quoting) = 0;
  virtual void closed(const wire::ClosedFirms& all) = 0;
};

/// One gateway's end of the exchange. Single-threaded: `poll` takes
/// everything that has arrived and gives it to the sessions, and what the
/// sessions send goes out from within their calls.
///
/// It learns the markets and their symbols from the reference data, and
/// from then on reads each market's execution reports (its own, filtered at
/// the engine) and its market data, from which it keeps every symbol's book
/// and its upper band: what an order without a limit price is set aside at.
class Connection {
 public:
  [[nodiscard]] static std::expected<std::unique_ptr<Connection>, std::string> create(
      dds::Participant& participant, const ConnectionOptions& options);

  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  Connection(Connection&&) = delete;
  Connection& operator=(Connection&&) = delete;
  ~Connection();

  /// `waker` is woken whenever something has arrived for `poll` to take, on
  /// any topic and in any market, those met later too. It must outlive the
  /// participant. Without one, `poll` is to be called all the time.
  void wake(dds::Waker& waker);

  /// One turn at `now` (Unix nanoseconds). Returns how many messages it took.
  std::size_t poll(std::int64_t now);

  /// Sends the engines what the sessions have asked of them since the last time. `poll` does it at
  /// its beginning; whoever has more for them after it does it at the end of the turn.
  void flush();

  /// A question to the data service that is not the sessions' own (a
  /// credential to check). Returns the correlation id its answer will
  /// carry; the answer goes to `replies`. One that changes nothing is asked
  /// again for a few seconds, one that changes something only of another
  /// data service than it went to; who asked gives up after a while.
  std::uint64_t ask(wire::ServiceRequest request);
  void answers_to(Replies* replies) noexcept;

  [[nodiscard]] Sessions& sessions() noexcept;
  /// This gateway instance, as the others and the data service know it.
  [[nodiscard]] std::uint64_t id() const noexcept;
  /// How many markets and symbols it knows.
  [[nodiscard]] std::size_t markets() const noexcept;
  /// Whether all that is listed is known: the data service tells it in one go, with nothing that
  /// says which record is the last, so it is when none has come for a moment.
  [[nodiscard]] bool knows_what_is_listed(std::int64_t now) const noexcept;
  [[nodiscard]] std::size_t symbols() const noexcept;
  /// Every symbol's book, kept up with its market's stream through its gaps:
  /// what is missing is asked of the engine again, and when the engine no
  /// longer has it the market's books are made anew from its snapshots.
  [[nodiscard]] const Books& books() const noexcept;
  /// Times that happened.
  [[nodiscard]] std::uint64_t book_resyncs() const noexcept;
  /// Where a market's stream is, for tests and metrics.
  struct Stream {
    /// The number of the next message to apply; 0 for a market that is not read.
    std::uint64_t next = 0;
    /// Messages that came a second time and were dropped.
    std::uint64_t repeats = 0;
    /// Messages kept until earlier ones have come.
    std::size_t held = 0;
  };
  [[nodiscard]] Stream market_data_stream(std::uint16_t market_id) const noexcept;
  /// The gateway's own execution reports of the market: numbered from 1
  /// for each gateway, repeats dropped, what is missing asked for again.
  /// When the engine no longer has it, every account is let go
  /// (`Sessions::reports_lost`).
  [[nodiscard]] Stream report_stream(std::uint16_t market_id) const noexcept;
  /// Ranges asked of the engines again, of either stream.
  [[nodiscard]] std::uint64_t asked_again() const noexcept;
  /// Times reports were lost for good.
  [[nodiscard]] std::uint64_t report_resyncs() const noexcept;
  /// Who is told of what happens to the books; null for no one.
  void book_events(BookEvents* events) noexcept;
  /// Who is told of the simulated traders; null for no one.
  void firm_events(FirmEvents* events) noexcept;
  /// Who is told of the world; null for no one, and then it is not read.
  void world_events(WorldEvents* events) noexcept;
  /// Asks for a headline to be out, and tells what a simulated trader says of a trade.
  void ask_for(const wire::Headline& headline);
  void tell(const wire::Said& said);
  void tell(const wire::RaceRun& race);
  void tell(const wire::Quoting& quoting);
  /// Whether the reference data has the symbol.
  [[nodiscard]] bool listed(SymbolKey symbol) const noexcept;
  /// Every instrument of the reference data, as last told.
  [[nodiscard]] const std::vector<wire::Instrument>& instruments() const noexcept;
  /// Every market of the reference data, as last told.
  [[nodiscard]] const std::vector<wire::Market>& market_records() const noexcept;
  /// Orders that could not be written to an engine, and samples of a market it cannot read.
  [[nodiscard]] std::uint64_t refused_orders() const noexcept;

  /// A node of the exchange as this gateway hears of it (§ Web API, the
  /// topology): an engine by what it says on `dse.engine.v1`, a gateway or a
  /// data service by `dse.node.v1`.
  struct Node {
    enum class Kind : std::uint8_t { gateway, engine, data_service };
    enum class Health : std::uint8_t { starting, ready, degraded };
    Kind kind = Kind::gateway;
    std::uint64_t id = 0;
    std::string name;
    Health health = Health::starting;
    /// Messages a second, between the last two times it was heard at work; 0 until the second.
    std::uint64_t rate = 0;
    /// Of an engine: the markets it owns.
    std::vector<std::uint16_t> markets;
    /// Of an engine: how long it took to acknowledge the last orders of the gateway that has sent
    /// it the most, in microseconds, the median and the 99th percentile; 0 while none has. Every
    /// gateway takes it from what they all say, so that it is the same whichever is asked.
    std::uint32_t ack_p50_us = 0;
    std::uint32_t ack_p99_us = 0;
    /// Of a gateway.
    std::uint32_t fix_sessions = 0;
    std::uint32_t web_connections = 0;
    /// Of a data service: it leads, and others are copies of it.
    bool leads = false;
    /// The version of the protocol it speaks.
    std::uint32_t protocol_version = 0;
  };
  /// Those heard within the last five seconds before `now`, engines first,
  /// then gateways, then data services, each kind by name.
  [[nodiscard]] std::vector<Node> nodes(std::int64_t now) const;
  /// The first engine or data service among them that speaks another version of the
  /// protocol than this gateway (§ Messaging), in words; empty when all speak the same.
  [[nodiscard]] std::string stranger(std::int64_t now) const;
  /// The number of the data service that is heard to lead; 0 for none.
  [[nodiscard]] std::uint64_t data_service(std::int64_t now) const noexcept;
  /// How many other gateways of the exchange are heard of.
  [[nodiscard]] std::size_t other_gateways() const noexcept;

 private:
  struct State;
  explicit Connection(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway
