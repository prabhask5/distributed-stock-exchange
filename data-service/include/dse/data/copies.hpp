#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

#include "dse/data/store.hpp"
#include "dse/wire/copy.hpp"

/// A data service that is several (§ Data service, "Copies"): one leads and writes, and the others
/// make each of its commits in their own databases as it makes them. They answer what is only read,
/// and one of them leads when the leader is gone.
namespace dse::data {

struct CopiesOptions {
  /// Who this copy is, for as long as its volume lives; never 0.
  std::uint64_t id = 0;
  /// Which run of it this is: another number each time.
  std::uint64_t life = 0;
  /// How many there are meant to be, with this one: when all of them are heard, nobody else is
  /// waited for.
  std::size_t of = 2;
  /// Where a database that is sent or received is kept meanwhile.
  std::filesystem::path directory;
  /// What a database holds that never was one of several: the fullest one leads.
  std::uint64_t recorded = 0;
  /// How often each says that it is there.
  std::int64_t say_every = 250'000'000;
  /// A leader that has said nothing for this long is gone.
  std::int64_t silence = 2'000'000'000;
  /// How long a copy that may lack something waits for one that has it, before it leads.
  std::int64_t patience = 20'000'000'000;
  /// How long the leader waits for a copy to have a commit before it goes on without that copy.
  std::int64_t ack_within = 1'000'000'000;
  /// Bytes of commits, or of a file, on their way to a copy at a time.
  std::size_t window = std::size_t{4} << 20U;
  /// And how many commits: each is a message at least, and one that has more on its way than the
  /// topic keeps loses what it was sent first.
  std::size_t commits_at_a_time = 256;
  std::size_t file_window = std::size_t{512} << 10U;
};

/// The protocol of one copy, on one thread, driven by calls: messages in, the time, and `send`
/// for messages out. It writes the commits of the leader to the store itself; what the service
/// does in each role is the service's.
class Copies {
 public:
  using Send = std::function<void(const wire::CopyMessage&)>;

  enum class Role : std::uint8_t {
    /// It has just started, or lost its leader: nobody leads as far as it knows.
    looking,
    following,
    leading,
  };

  Copies(CopiesOptions options, Store& store, Send send, std::int64_t now);
  Copies(const Copies&) = delete;
  Copies& operator=(const Copies&) = delete;
  Copies(Copies&&) = delete;
  Copies& operator=(Copies&&) = delete;
  ~Copies();

  void hear(const wire::CopyMessage& message, std::int64_t now);
  void tick(std::int64_t now);

  [[nodiscard]] Role role() const noexcept;
  /// Of a copy that follows: it has all that its leader has, but for what is on its way.
  [[nodiscard]] bool in_step() const noexcept;
  /// Whom it follows, or itself when it leads; 0 when nobody leads.
  [[nodiscard]] std::uint64_t leader() const noexcept;
  /// It cannot follow its leader, whose database is of a newer version than this program.
  [[nodiscard]] bool outdated() const noexcept;
  /// Another one has this one's number: its volume was made from this one's, or this one's from it.
  [[nodiscard]] bool has_a_twin() const noexcept;
  /// Of a leader: how many copies are in step with it.
  [[nodiscard]] std::size_t copies_in_step() const noexcept;

  /// Somebody else, a gateway, says that it hears `leader`, or `leader` itself does, elsewhere than
  /// among the copies: a copy that does not hear it is cut off from it, or it has not been told
  /// that it has copies, and this one must not lead beside it.
  void witnessed(std::uint64_t leader, std::int64_t now);

  // --- the leader's commits ---

  /// Whether what the commit changed may be told to those who asked for it: a copy that would
  /// lead next has it, or there is none.
  [[nodiscard]] bool kept_by_another(std::int64_t seq) noexcept;
  /// It has waited long enough: whoever does not have the commit is not in step any more.
  void go_on_without(std::int64_t seq);

  // --- a whole database ---

  /// The leader's database has arrived, in this file: it is to take the place of the store's.
  /// The store is closed and opened anew by the caller, who then calls `reopened`.
  [[nodiscard]] std::optional<std::filesystem::path> arrived();
  void reopened(Store& store);

  // --- leaving ---

  /// This copy is to stop. A leader says so to the copy that has everything, which leads from then
  /// on; another says that it follows nobody. Called with each turn until it is true: nobody is
  /// left to wait for. The caller writes nothing any more.
  [[nodiscard]] bool leave(std::int64_t now);

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::data
