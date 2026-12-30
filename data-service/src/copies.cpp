#include "dse/data/copies.hpp"

#include <fcntl.h>
#include <sodium.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <format>
#include <fstream>
#include <map>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "dse/common/log.hpp"
#include "dse/data/database.hpp"
#include "dse/wire/common.hpp"

namespace dse::data {

namespace {

/// Somebody who has not been heard for this many times as long as they are to say something in is
/// not counted on; one forgotten is not known at all.
constexpr std::int64_t kHeardWithin = 5;
constexpr std::int64_t kForgottenAfter = 40;
/// Commits that a copy does not say it has are sent again after this long without any progress,
/// as is what asks for a file. Each time that nothing has come of it, twice as long is waited, up
/// to the most: a copy that is only slow would have all of it to go through once more.
constexpr std::int64_t kAgainAfter = 500'000'000;
constexpr std::int64_t kAgainAtMost = 4'000'000'000;
/// A file that nobody asked for any more is deleted.
constexpr std::int64_t kFileUnused = 60'000'000'000;
/// How often a database that is written to a file goes on to the disk, and how much of one that
/// comes in.
constexpr std::chrono::milliseconds kWriteOutEvery{100};
constexpr std::uint64_t kWriteOutBytes = std::uint64_t{8} << 20U;
/// There is a file of this name while a copy leads and no other is in step with it: whatever it
/// was told last, nobody else was.
constexpr const char* kAlone = "leads-alone";
constexpr const char* kArriving = "arriving.db";

wire::CopyPosition to_wire(const Point& point) {
  wire::CopyPosition position;
  position.term(static_cast<std::uint64_t>(point.term));
  position.leader(static_cast<std::uint64_t>(point.leader));
  position.seq(static_cast<std::uint64_t>(point.seq));
  return position;
}

Point from_wire(const wire::CopyPosition& position) {
  return {.term = static_cast<std::int64_t>(position.term()),
          .leader = static_cast<std::int64_t>(position.leader()),
          .seq = static_cast<std::int64_t>(position.seq())};
}

/// The SHA-256 of what comes a piece at a time.
class Digest {
 public:
  Digest() { crypto_hash_sha256_init(&state_); }
  void add(const void* bytes, std::size_t size) {
    crypto_hash_sha256_update(&state_, static_cast<const unsigned char*>(bytes), size);
  }
  [[nodiscard]] std::vector<std::uint8_t> done() {
    std::vector<std::uint8_t> digest(crypto_hash_sha256_BYTES);
    crypto_hash_sha256_final(&state_, digest.data());
    return digest;
  }

 private:
  crypto_hash_sha256_state state_{};
};

/// Puts on the disk what was written to a file so far. Gigabytes that wait in memory go there all
/// at once with the next commit of the database beside them, which then takes seconds.
void write_out(const std::filesystem::path& path) {
  const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file >= 0) {
    ::fdatasync(file);
    ::close(file);
  }
}

/// The SHA-256 of a file; nothing if it cannot be read.
std::optional<std::vector<std::uint8_t>> digest_of(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  Digest digest;
  std::vector<char> bytes(std::size_t{1} << 20U);
  while (file) {
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    digest.add(bytes.data(), static_cast<std::size_t>(file.gcount()));
  }
  if (!file.eof()) {
    return std::nullopt;
  }
  return digest.done();
}

/// The leader's database as of a moment, in a file: made beside what the service does, then sent
/// to the copies that ask for it.
struct Sending {
  Sending() = default;
  Sending(const Sending&) = delete;
  Sending& operator=(const Sending&) = delete;
  Sending(Sending&&) = delete;
  Sending& operator=(Sending&&) = delete;
  ~Sending() {
    if (making.joinable()) {
      making.join();
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }

  std::uint64_t id = 0;
  std::filesystem::path path;
  std::thread making;
  /// Set last by the thread; the rest is then the owner's to read.
  std::atomic<bool> made{false};
  std::string error;
  std::uint64_t size = 0;
  std::int64_t seq = 0;
  std::vector<std::uint8_t> digest;
  std::ifstream file;
  std::int64_t used_at = 0;
};

/// The leader's database on its way here.
struct Receiving {
  std::uint64_t id = 0;
  std::uint64_t size = 0;
  std::uint64_t have = 0;
  /// Up to where it was asked for.
  std::uint64_t asked_to = 0;
  std::int64_t asked_at = 0;
  std::vector<std::uint8_t> digest;
  /// Of what has come: a database of gigabytes is not read again when the last of it is here, which
  /// would take longer than a leader may be silent.
  Digest so_far;
  std::uint64_t written_out = 0;
  std::ofstream file;
};

/// What is known of another copy.
struct Other {
  Point point;
  std::uint32_t schema = 0;
  std::uint64_t recorded = 0;
  std::uint64_t following = 0;
  bool complete = false;
  bool leads = false;
  std::int64_t heard_at = 0;

  // Of one that follows this one, which leads:
  bool needs_file = false;
  std::int64_t next = 0;
  /// Commits it was sent and has not said it has, and their sizes.
  std::deque<std::pair<std::int64_t, std::size_t>> flying;
  std::size_t flying_bytes = 0;
  std::int64_t progress_at = 0;
  std::int64_t again_after = kAgainAfter;
  bool in_step = false;
};

}  // namespace

struct Copies::State {
  State(CopiesOptions given, Store& on, Send out, std::int64_t now)
      : options(std::move(given)),
        store(&on),
        send(std::move(out)),
        since(now),
        heard_leader(now) {}

  CopiesOptions options;
  Store* store;
  Send send;

  Role role = Role::looking;
  /// Of a copy: the leader says so of it; its program is too old for the leader's database; a
  /// commit did not fit; the leader's database is here.
  bool in_step = false;
  bool outdated = false;
  bool differs = false;
  bool arrived = false;
  bool say_now = true;
  bool twin = false;
  std::uint32_t arriving_part = 0;
  /// Since when it is looking.
  std::int64_t since;
  std::uint64_t leader = 0;
  std::int64_t heard_leader;
  std::int64_t leader_term = 0;
  std::map<std::uint64_t, Other> others;
  std::int64_t last_term = 0;  // the last anyone has said
  std::uint64_t witness_of = 0;
  std::int64_t witnessed_at = 0;
  /// When somebody last heard anyone but this copy lead; 0 for never.
  std::int64_t elsewhere_at = 0;
  std::int64_t said_at = 0;
  /// The last turn of this one.
  std::int64_t turned_at = 0;

  // As the leader:
  /// Commits up to this one were told to whoever asked for them with no copy having them.
  std::int64_t told_alone = 0;
  /// How far this one was when it last said so.
  std::int64_t said_seq = 0;
  std::unique_ptr<Sending> sending;
  std::int64_t leaving_since = 0;

  // As a copy:
  std::int64_t arriving_seq = 0;
  std::vector<std::uint8_t> arriving;
  std::optional<Receiving> receiving;

  /// A process that stood still, or was busy with something else, has heard nobody meanwhile: that
  /// is not the others' silence, and they have their time from now on.
  void turn(std::int64_t now) {
    const std::int64_t away = turned_at == 0 ? 0 : now - turned_at;
    turned_at = now;
    if (away < options.silence / 2) {
      return;
    }
    heard_leader = std::min(now, heard_leader + away);
    since = std::min(now, since + away);
    for (auto& [id, other] : others) {
      other.heard_at = std::min(now, other.heard_at + away);
    }
  }

  // --- saying ----------------------------------------------------------------------

  wire::CopyMessage message(std::uint64_t to) const {
    wire::CopyMessage made;
    made.protocol_version(wire::PROTOCOL_VERSION);
    made.from_copy(options.id);
    made.from_life(options.life);
    made.to_copy(to);
    return made;
  }

  void say(std::int64_t now) {
    said_at = now;
    say_now = false;
    wire::CopyMessage all = message(0);
    const Point at = store->point();
    if (role == Role::leading) {
      wire::CopyLeads leads;
      leads.position(to_wire(at));
      leads.schema(static_cast<std::uint32_t>(Store::schema()));
      for (const auto& [id, other] : others) {
        if (other.in_step && leads.in_step().size() < 16) {
          leads.in_step().push_back(id);
        }
        if (other.needs_file && leads.need_file().size() < 16) {
          wire::CopyJudged judged;
          judged.copy(id);
          judged.at(to_wire(other.point));
          leads.need_file().push_back(judged);
        }
      }
      said_seq = at.seq;
      all.body().leads(leads);
    } else {
      wire::CopyStands stands;
      stands.position(to_wire(at));
      stands.schema(static_cast<std::uint32_t>(Store::schema()));
      stands.recorded(options.recorded);
      stands.following(role == Role::following ? leader : 0);
      stands.complete(complete());
      all.body().stands(stands);
    }
    send(all);
  }

  // --- who leads -------------------------------------------------------------------

  [[nodiscard]] bool heard(const Other& other, std::int64_t now) const {
    return now - other.heard_at < kHeardWithin * options.say_every;
  }

  /// See `CopyStands.complete`.
  [[nodiscard]] bool complete() const {
    return in_step || store->point().leader == static_cast<std::int64_t>(options.id);
  }

  /// The same, or this copy is at least as far as one that says so: the commits of a term are one
  /// line, and whoever is further on it has what the other has.
  [[nodiscard]] bool covers(std::int64_t now) const {
    const Point at = store->point();
    return complete() || std::ranges::any_of(others, [&](const auto& other) {
             return other.second.complete && heard(other.second, now) &&
                    other.second.point.term == at.term && other.second.point.seq <= at.seq;
           });
  }

  /// What makes one copy the better leader: the later term, how far it is, what it holds, and then
  /// its number, so that two never think the same of themselves.
  using Rank = std::tuple<std::int64_t, std::int64_t, std::uint64_t, std::uint64_t>;
  [[nodiscard]] Rank own_rank() const {
    const Point at = store->point();
    return {at.term, at.seq, options.recorded, ~options.id};
  }
  [[nodiscard]] static Rank rank_of(std::uint64_t id, const Other& other) {
    return {other.point.term, other.point.seq, other.recorded, ~id};
  }
  [[nodiscard]] bool best(std::int64_t now) const {
    const Rank own = own_rank();
    return std::ranges::none_of(others, [&](const auto& other) {
      return heard(other.second, now) && rank_of(other.first, other.second) > own;
    });
  }

  void look(std::int64_t now) {
    role = Role::looking;
    leader = 0;
    since = now;
    outdated = false;
    receiving.reset();
    arriving_seq = 0;
    say_now = true;
  }

  void lead(std::int64_t now, const char* why) {
    const auto wall = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    receiving.reset();
    role = Role::leading;
    leader = options.id;
    in_step = false;
    outdated = false;
    differs = false;
    leaving_since = 0;
    for (auto& [id, other] : others) {
      other.in_step = false;
      other.needs_file = false;
      stop_sending(other);
      other.next = 0;
    }
    alone(true);
    if (const auto begun =
            store->begin_term(static_cast<std::int64_t>(options.id), wall, last_term);
        !begun) {
      LOG_ERROR(log::logger(), "this copy cannot lead: {}", begun.error());
      look(now);
      return;
    }
    const Point at = store->point();
    last_term = at.term;
    told_alone = at.seq;
    LOG_INFO(log::logger(), "this copy leads from commit {} on, in term {}: {}", at.seq, at.term,
             why);
    say(now);
  }

  void follow(std::uint64_t whom, std::int64_t term, std::int64_t now) {
    if (role == Role::leading) {
      LOG_WARNING(log::logger(), "copy {} leads in term {}: this one follows it", whom, term);
      // What is still to be written is of its own time as the leader. It is written now, so that
      // the position it tells next is behind it: the new leader then sees that the two differ.
      store->flush();
      alone(false);
      sending.reset();
    } else if (leader != whom) {
      LOG_INFO(log::logger(), "following copy {}, which leads in term {}", whom, term);
    }
    if (role != Role::following || leader != whom || leader_term != term) {
      receiving.reset();
      arriving_seq = 0;
      in_step = false;
      say_now = true;
    }
    role = Role::following;
    leader = whom;
    leader_term = term;
    heard_leader = now;
  }

  /// Nobody leads: whether this copy does from now on.
  void decide(std::int64_t now) {
    if (now - since < 2 * options.say_every || !best(now)) {
      return;
    }
    if (elsewhere_at != 0 && now - elsewhere_at < options.silence * 3 / 4) {
      return;  // somebody leads, whom this copy does not hear or who does not know of it
    }
    std::size_t there = 1;
    bool someone_follows = false;
    for (const auto& [id, other] : others) {
      if (heard(other, now)) {
        ++there;
        someone_follows =
            someone_follows || (other.following != 0 && other.following != options.id);
      }
    }
    if (there >= options.of && !someone_follows) {
      lead(now, "all copies are there, and none is further");
      return;
    }
    // Someone is missing, who may have what this one has not.
    std::error_code ignored;
    const bool was_alone = std::filesystem::exists(options.directory / kAlone, ignored);
    if (now - since >= (was_alone && !someone_follows ? options.silence : options.patience)) {
      lead(now, was_alone ? "it led, and no copy was in step with it"
                          : "no copy that may be further has come");
    }
  }

  /// The leader has not been heard for a while: whether this copy takes its place.
  void mind_the_leader(std::int64_t now) {
    if (now - heard_leader < options.silence ||
        (witness_of == leader && now - witnessed_at < options.silence * 3 / 4)) {
      return;
    }
    const bool has_all = covers(now);
    if (!has_all && now - heard_leader < options.patience) {
      return;
    }
    if (!best(now)) {
      return;  // that one leads in a moment
    }
    if (!has_all) {
      LOG_ERROR(log::logger(),
                "copy {} is gone, and this one may not have had all that it had: what it was told "
                "last may be lost",
                leader);
    }
    lead(now, "the copy that led is gone");
  }

  // --- the leader's side -----------------------------------------------------------

  static void stop_sending(Other& other) {
    other.flying.clear();
    other.flying_bytes = 0;
  }

  void alone(bool is) const {
    const std::filesystem::path mark = options.directory / kAlone;
    std::error_code ignored;
    if (is) {
      const std::ofstream made(mark);
    } else {
      std::filesystem::remove(mark, ignored);
    }
  }

  /// A copy that follows has said how far it is.
  void judge(std::uint64_t id, Other& other, std::int64_t now) {
    if (other.schema < static_cast<std::uint32_t>(Store::schema())) {
      other.needs_file = false;  // it can take neither: it waits for its own new version
      out_of_step(id, other, "it is an older version");
      return;
    }
    const Point here = store->point();
    const bool same = (other.point.term == here.term && other.point.leader == here.leader &&
                       other.point.seq <= here.seq) ||
                      store->has_been(other.point);
    if (!same || !store->keeps_after(other.point.seq)) {
      say_now = say_now || !other.needs_file;
      other.needs_file = true;
      stop_sending(other);
      other.next = 0;
      out_of_step(id, other, "it needs the whole database");
      return;
    }
    other.needs_file = false;
    const std::int64_t has = other.point.seq;
    while (!other.flying.empty() && other.flying.front().first <= has) {
      other.flying_bytes -= other.flying.front().second;
      other.flying.pop_front();
      other.progress_at = now;
      other.again_after = kAgainAfter;
    }
    if (other.next <= has) {
      stop_sending(other);
      other.next = has + 1;
      other.progress_at = now;
    }
    if (!other.in_step && has >= told_alone && has >= said_seq) {
      other.in_step = true;
      alone(false);
      LOG_INFO(log::logger(), "copy {} is in step, at commit {}", id, has);
      say_now = true;
    }
    pass_on(id, other, now);
  }

  void out_of_step(std::uint64_t id, Other& other, std::string_view why) {
    if (!other.in_step) {
      return;
    }
    other.in_step = false;
    LOG_WARNING(log::logger(), "copy {} is not in step any more: {}", id, why);
    say_now = true;
    if (std::ranges::none_of(others, [](const auto& one) { return one.second.in_step; })) {
      alone(true);
    }
  }

  /// The commits a copy does not have, as many as may be on their way at a time.
  void pass_on(std::uint64_t id, Other& other, std::int64_t now) const {
    if (other.needs_file || other.next == 0) {
      return;
    }
    if (!other.flying.empty() && now - other.progress_at > other.again_after) {
      other.next = other.flying.front().first;
      stop_sending(other);
      other.progress_at = now;
      other.again_after = std::min(2 * other.again_after, kAgainAtMost);
    }
    while (other.flying_bytes < options.window && other.flying.size() < options.commits_at_a_time) {
      const std::vector<Commit> commits =
          store->commits_after(other.next - 1, options.window - other.flying_bytes,
                               options.commits_at_a_time - other.flying.size());
      if (commits.empty()) {
        return;
      }
      for (const Commit& commit : commits) {
        if (other.flying.empty()) {
          other.progress_at = now;
        }
        pass_on(id, commit);
        other.flying.emplace_back(commit.seq, commit.patch->size());
        other.flying_bytes += commit.patch->size();
        other.next = commit.seq + 1;
      }
    }
  }

  void pass_on(std::uint64_t id, const Commit& commit) const {
    const std::vector<std::uint8_t>& patch = *commit.patch;
    const std::size_t parts =
        std::max<std::size_t>(1, (patch.size() + wire::COPY_BYTES - 1) / wire::COPY_BYTES);
    for (std::size_t part = 0; part < parts; ++part) {
      const std::size_t from = part * wire::COPY_BYTES;
      const std::size_t to = std::min<std::size_t>(from + wire::COPY_BYTES, patch.size());
      wire::CopyChange change;
      change.term(static_cast<std::uint64_t>(last_term));
      change.seq(static_cast<std::uint64_t>(commit.seq));
      change.part(static_cast<std::uint32_t>(part));
      change.parts(static_cast<std::uint32_t>(parts));
      change.bytes().assign(patch.begin() + static_cast<std::ptrdiff_t>(from),
                            patch.begin() + static_cast<std::ptrdiff_t>(to));
      wire::CopyMessage one = message(id);
      one.body().change(std::move(change));
      send(one);
    }
  }

  /// Part of the whole database, to a copy that needs it.
  void give_file(std::uint64_t to, const wire::CopyWantsFile& wanted, std::int64_t now) {
    if (sending && sending->made &&
        (!sending->error.empty() || !store->keeps_after(sending->seq))) {
      if (!sending->error.empty()) {
        LOG_ERROR(log::logger(), "the database cannot be written to a file for a copy: {}",
                  sending->error);
        if (now - sending->used_at < kAgainAfter * 20) {
          return;
        }
      }
      sending.reset();
    }
    if (!sending) {
      make_file(now);
      return;
    }
    if (!sending->made) {
      return;
    }
    sending->used_at = now;
    std::uint64_t offset = wanted.file_id() == sending->id ? wanted.offset() : 0;
    const std::uint64_t end = std::min(sending->size, offset + options.file_window);
    while (offset < end) {
      wire::CopyFile part;
      part.file_id(sending->id);
      part.size(sending->size);
      part.offset(offset);
      part.sha256(sending->digest);
      part.bytes().resize(std::min<std::uint64_t>(wire::COPY_BYTES, end - offset));
      sending->file.clear();
      sending->file.seekg(static_cast<std::streamoff>(offset));
      sending->file.read(
          reinterpret_cast<char*>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
              part.bytes().data()),
          static_cast<std::streamsize>(part.bytes().size()));
      if (!sending->file) {
        LOG_ERROR(log::logger(), "the file for a copy cannot be read");
        sending.reset();
        return;
      }
      offset += part.bytes().size();
      wire::CopyMessage one = message(to);
      one.body().file(std::move(part));
      send(one);
    }
  }

  void make_file(std::int64_t now) {
    sending = std::make_unique<Sending>();
    randombytes_buf(&sending->id, sizeof sending->id);
    sending->path = options.directory / std::format("leaving-{:016x}.db", sending->id);
    sending->used_at = now;
    LOG_INFO(log::logger(), "a copy needs the whole database: it is written to a file");
    sending->making = std::thread([raw = sending.get(), from = store->file()] {
      const std::jthread to_the_disk([&](const std::stop_token& enough) {
        while (!enough.stop_requested()) {
          std::this_thread::sleep_for(kWriteOutEvery);
          write_out(raw->path);
        }
      });
      const auto done = [&]() -> std::expected<void, std::string> {
        auto database = Database::open(from);
        if (!database) {
          return std::unexpected(std::move(database.error()));
        }
        if (auto written = database->write_copy(raw->path); !written) {
          return written;
        }
        auto copy = Database::open(raw->path, Database::Access::read_only);
        if (!copy) {
          return std::unexpected(std::move(copy.error()));
        }
        auto seq = copy->prepare("SELECT seq FROM copied");
        if (!seq || !seq->step().value_or(false)) {
          return std::unexpected("it does not say how far it is");
        }
        raw->seq = seq->integer(0);
        auto digest = digest_of(raw->path);
        std::error_code failed;
        raw->size = std::filesystem::file_size(raw->path, failed);
        if (!digest || failed) {
          return std::unexpected("it cannot be read again");
        }
        raw->digest = std::move(*digest);
        raw->file.open(raw->path, std::ios::binary);
        return {};
      }();
      raw->error = done ? std::string{} : done.error();
      raw->made = true;
    });
  }

  // --- a copy's side ---------------------------------------------------------------

  void take_change(const wire::CopyChange& change, std::int64_t now) {
    if (differs || receiving || arrived ||
        change.term() != static_cast<std::uint64_t>(leader_term)) {
      return;
    }
    const auto seq = static_cast<std::int64_t>(change.seq());
    if (seq != store->point().seq + 1) {
      return;  // it has it, or something before it is missing: that is sent again
    }
    if (change.part() == 0) {
      arriving.clear();
      arriving_seq = seq;
      arriving_part = 0;
    }
    if (seq != arriving_seq || change.part() != arriving_part) {
      return;
    }
    arriving.insert(arriving.end(), change.bytes().begin(), change.bytes().end());
    if (++arriving_part < change.parts()) {
      return;
    }
    arriving_seq = 0;
    const auto made = store->make(
        {.seq = seq,
         .patch = std::make_shared<const std::vector<std::uint8_t>>(std::exchange(arriving, {}))});
    if (!made) {
      if (store->broken()) {
        return;  // the disk: the service ends
      }
      LOG_ERROR(log::logger(),
                "commit {} of the leader does not fit this database, which is fetched anew: {}",
                seq, made.error());
      differs = true;
      want_file(now);
      return;
    }
    say(now);
  }

  void want_file(std::int64_t now) {
    if (receiving || arrived) {
      return;
    }
    LOG_INFO(log::logger(), "asking copy {} for the whole database", leader);
    ask_for_file(receiving.emplace(), now);
  }

  void ask_for_file(Receiving& file, std::int64_t now) const {
    wire::CopyWantsFile wants;
    wants.file_id(file.id);
    wants.offset(file.have);
    file.asked_at = now;
    file.asked_to = file.have + options.file_window;
    wire::CopyMessage one = message(leader);
    one.body().wants_file(wants);
    send(one);
  }

  void take_file(const wire::CopyFile& part, std::int64_t now) {
    if (!receiving) {
      return;
    }
    Receiving& file = *receiving;
    if (part.file_id() != file.id) {
      if (part.offset() != 0) {
        return;
      }
      file = Receiving{};
      file.id = part.file_id();
      file.size = part.size();
      file.digest = part.sha256();
      file.asked_to = options.file_window;
      file.file.open(options.directory / kArriving, std::ios::binary | std::ios::trunc);
    }
    if (part.offset() != file.have) {
      return;  // it has it, or something before it is missing: asked for again
    }
    file.file.write(
        reinterpret_cast<const char*>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
            part.bytes().data()),
        static_cast<std::streamsize>(part.bytes().size()));
    file.so_far.add(part.bytes().data(), part.bytes().size());
    file.have += part.bytes().size();
    if (file.have - file.written_out >= kWriteOutBytes) {
      file.file.flush();
      write_out(options.directory / kArriving);
      file.written_out = file.have;
    }
    file.asked_at = now;
    if (file.have < file.size) {
      if (file.have >= std::min(file.asked_to, file.size)) {
        ask_for_file(file, now);
      }
      return;
    }
    file.file.close();
    const bool written = !file.file.fail();
    const bool whole = written && file.so_far.done() == file.digest;
    receiving.reset();
    if (whole) {
      LOG_INFO(log::logger(), "the leader's database has arrived: {} bytes", part.size());
      arrived = true;
    } else {
      LOG_ERROR(log::logger(), "the leader's database did not arrive whole: asked for again");
      want_file(now);
    }
  }

  // --- messages --------------------------------------------------------------------

  void hear_leads(std::uint64_t from, const wire::CopyLeads& leads, std::int64_t now) {
    Other& other = others[from];
    other.point = from_wire(leads.position());
    other.leads = true;
    other.following = from;
    other.schema = leads.schema();
    last_term = std::max(last_term, other.point.term);
    const std::int64_t own_term = store->point().term;
    if (role == Role::leading) {
      // Two that lead: they did not hear each other. The later term stays; of one term, the
      // lower number.
      if (std::tuple(other.point.term, ~from) < std::tuple(own_term, ~options.id)) {
        say_now = true;
        return;
      }
    } else if (other.point.term < own_term) {
      // It leads from further back than this one is: it was started with an old database.
      if (best(now)) {
        lead(now, "the copy that led is of an earlier term than this one");
      }
      return;
    }
    follow(from, other.point.term, now);
    outdated = leads.schema() > static_cast<std::uint32_t>(Store::schema());
    const bool now_in_step = std::ranges::contains(leads.in_step(), options.id);
    if (now_in_step != in_step) {
      in_step = now_in_step;
      LOG_INFO(log::logger(), "{}", in_step ? "in step with the leader" : "not in step any more");
    }
    const wire::CopyPosition here = to_wire(store->point());
    if (!outdated && std::ranges::any_of(leads.need_file(), [&](const wire::CopyJudged& judged) {
          return judged.copy() == options.id && judged.at() == here;
        })) {
      want_file(now);
    }
  }

  void hear_stands(std::uint64_t from, const wire::CopyStands& stands, std::int64_t now) {
    Other& other = others[from];
    const bool led = std::exchange(other.leads, false);
    other.point = from_wire(stands.position());
    other.schema = stands.schema();
    other.recorded = stands.recorded();
    other.following = stands.following();
    other.complete = stands.complete();
    last_term = std::max(last_term, other.point.term);
    if (role == Role::following && from == leader && led) {
      // It has started again, or follows someone else by now.
      look(now);
      return;
    }
    if (role == Role::leading) {
      if (stands.following() == options.id) {
        judge(from, other, now);
      } else {
        out_of_step(from, other, "it does not follow this one any more");
      }
    }
  }

  void hear_leaves(std::uint64_t from, const wire::CopyLeaves& leaves, std::int64_t now) {
    others.erase(from);
    if (role != Role::following || from != leader) {
      return;
    }
    if (leaves.heir() == options.id && leaves.position() == to_wire(store->point())) {
      lead(now, "the copy that led is stopping");
      return;
    }
    look(now);
  }
};

Copies::Copies(CopiesOptions options, Store& store, Send send, std::int64_t now)
    : state_(std::make_unique<State>(std::move(options), store, std::move(send), now)) {
  // What an earlier life left.
  std::error_code ignored;
  std::filesystem::remove(state_->options.directory / kArriving, ignored);
  for (const auto& entry :
       std::filesystem::directory_iterator(state_->options.directory, ignored)) {
    if (entry.path().filename().string().starts_with("leaving-")) {
      std::filesystem::remove(entry.path(), ignored);
    }
  }
}

Copies::~Copies() = default;

void Copies::hear(const wire::CopyMessage& message, std::int64_t now) {
  State& state = *state_;
  state.turn(now);
  const std::uint64_t from = message.from_copy();
  state.twin =
      state.twin || (from == state.options.id && message.from_life() != state.options.life);
  if (message.protocol_version() != wire::PROTOCOL_VERSION || from == 0 ||
      from == state.options.id ||
      (message.to_copy() != 0 && message.to_copy() != state.options.id)) {
    return;
  }
  state.others[from].heard_at = now;
  const bool from_leader = state.role == Role::following && from == state.leader;
  if (from_leader) {
    state.heard_leader = now;
  }
  switch (message.body()._d()) {
    case wire::CopyKind::COPY_STANDS:
      state.hear_stands(from, message.body().stands(), now);
      return;
    case wire::CopyKind::COPY_LEADS:
      state.hear_leads(from, message.body().leads(), now);
      return;
    case wire::CopyKind::COPY_CHANGE:
      if (from_leader) {
        state.take_change(message.body().change(), now);
      }
      return;
    case wire::CopyKind::COPY_WANTS_FILE:
      if (state.role == Role::leading) {
        state.give_file(from, message.body().wants_file(), now);
      }
      return;
    case wire::CopyKind::COPY_FILE:
      if (from_leader) {
        state.take_file(message.body().file(), now);
      }
      return;
    case wire::CopyKind::COPY_LEAVES:
      state.hear_leaves(from, message.body().leaves(), now);
      return;
    default:
      return;  // of a later version
  }
}

void Copies::tick(std::int64_t now) {
  State& state = *state_;
  state.turn(now);
  if (state.leaving_since != 0 || state.arrived) {
    return;
  }
  std::erase_if(state.others, [&](const auto& other) {
    return now - other.second.heard_at > kForgottenAfter * state.options.say_every;
  });
  switch (state.role) {
    case Role::looking:
      state.decide(now);
      break;
    case Role::following:
      if (state.receiving && now - state.receiving->asked_at > kAgainAfter) {
        state.ask_for_file(*state.receiving, now);
      }
      state.mind_the_leader(now);
      break;
    case Role::leading:
      for (auto& [id, other] : state.others) {
        if (!state.heard(other, now)) {
          state.out_of_step(id, other, "it says nothing");
        } else if (other.following == state.options.id) {
          state.pass_on(id, other, now);
        }
      }
      if (state.sending && state.sending->made && now - state.sending->used_at > kFileUnused) {
        state.sending.reset();
      }
      break;
  }
  if (state.say_now || now - state.said_at >= state.options.say_every) {
    state.say(now);
  }
}

Copies::Role Copies::role() const noexcept { return state_->role; }
bool Copies::in_step() const noexcept { return state_->role == Role::following && state_->in_step; }
std::uint64_t Copies::leader() const noexcept { return state_->leader; }
bool Copies::outdated() const noexcept { return state_->outdated; }

bool Copies::has_a_twin() const noexcept { return state_->twin; }

std::size_t Copies::copies_in_step() const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(
      state_->others, [](const auto& other) { return other.second.in_step; }));
}

void Copies::witnessed(std::uint64_t leader, std::int64_t now) {
  if (leader == 0 || leader == state_->options.id) {
    return;
  }
  state_->elsewhere_at = now;
  if (leader == state_->leader) {
    state_->witness_of = leader;
    state_->witnessed_at = now;
  }
}

bool Copies::kept_by_another(std::int64_t seq) noexcept {
  bool any = false;
  for (const auto& [id, other] : state_->others) {
    if (other.in_step) {
      any = true;
      if (other.point.seq >= seq) {
        return true;
      }
    }
  }
  if (any && state_->role == Role::leading) {
    return false;
  }
  state_->told_alone = std::max(state_->told_alone, seq);
  return true;
}

void Copies::go_on_without(std::int64_t seq) {
  for (auto& [id, other] : state_->others) {
    if (other.in_step && other.point.seq < seq) {
      state_->out_of_step(id, other, "it did not take a commit in time");
    }
  }
}

std::optional<std::filesystem::path> Copies::arrived() {
  if (!state_->arrived) {
    return std::nullopt;
  }
  return state_->options.directory / kArriving;
}

void Copies::reopened(Store& store) {
  state_->store = &store;
  state_->arrived = false;
  state_->differs = false;
  state_->arriving_seq = 0;
  state_->say_now = true;
}

bool Copies::leave(std::int64_t now) {
  State& state = *state_;
  if (state.role != Role::leading) {
    // Whoever leads need not wait for it.
    state.role = Role::looking;
    state.say(now);
    return true;
  }
  if (state.leaving_since == 0) {
    state.leaving_since = now;
  }
  const Point at = state.store->point();
  std::uint64_t heir = 0;
  for (auto& [id, other] : state.others) {
    if (other.in_step && state.heard(other, now)) {
      if (other.point.seq == at.seq) {
        heir = id;
        break;
      }
      state.pass_on(id, other, now);
    }
  }
  if (heir == 0) {
    // Nobody has everything yet, or nobody ever will.
    return state.leaving_since + (3 * state.options.ack_within) <= now || copies_in_step() == 0;
  }
  state.alone(false);
  wire::CopyLeaves leaves;
  leaves.position(to_wire(at));
  leaves.heir(heir);
  wire::CopyMessage all = state.message(0);
  all.body().leaves(leaves);
  state.send(all);
  LOG_INFO(log::logger(), "copy {} leads from here on", heir);
  state.role = Role::looking;
  return true;
}

}  // namespace dse::data
