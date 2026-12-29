#pragma once

#include <algorithm>
#include <cstdint>

/// The limit on how fast one session may send (§ Gateway and § Security).
namespace dse::gateway {

struct RateLimit {
  /// Messages a second, sustained, and how many may come at once.
  std::int64_t per_second = 50;
  std::int64_t burst = 100;
};

/// The limits of § Security: a FIX session, a web session, a guest's.
inline constexpr RateLimit kFixRate{.per_second = 50, .burst = 100};
inline constexpr RateLimit kWebRate{.per_second = 20, .burst = 40};
inline constexpr RateLimit kGuestRate{.per_second = 10, .burst = 20};
/// All guests of a gateway together: a crowd of them can neither fill the disk nor leave the data
/// service behind.
inline constexpr RateLimit kAllGuestsRate{.per_second = 500, .burst = 1000};
/// A bot of the simulator speaks for every symbol at once (§ Simulator: a higher tier).
inline constexpr RateLimit kBotRate{.per_second = 5000, .burst = 10'000};

/// A token bucket: a message takes a token, tokens come back at the
/// sustained rate, and at most `burst` are kept. Times are nanoseconds of
/// any clock that does not go back.
///
/// A session that keeps sending beyond its limit is to be logged out: that
/// is when the messages refused since the bucket was last full number more
/// than twice the burst. A client that stops for long enough for the bucket
/// to fill starts over.
class RateLimiter {
 public:
  enum class Verdict : std::uint8_t {
    allowed,
    /// Rejected with `rate limit exceeded`.
    refused,
    /// Refused, and the session has kept at it: log it out.
    log_out,
  };

  constexpr RateLimiter(const RateLimit& limit, std::int64_t now) noexcept
      : limit_(limit), tokens_(limit.burst * kNanoseconds), at_(now) {}

  [[nodiscard]] constexpr Verdict message(std::int64_t now) noexcept {
    // Tokens are counted in nanoseconds of the sustained rate, so that no fraction is lost.
    const std::int64_t full = limit_.burst * kNanoseconds;
    tokens_ = std::min(full, tokens_ + (std::max<std::int64_t>(now - at_, 0) * limit_.per_second));
    at_ = std::max(at_, now);
    if (tokens_ == full) {
      refused_ = 0;
    }
    if (tokens_ >= kNanoseconds) {
      tokens_ -= kNanoseconds;
      return Verdict::allowed;
    }
    return ++refused_ > 2 * limit_.burst ? Verdict::log_out : Verdict::refused;
  }

 private:
  static constexpr std::int64_t kNanoseconds = 1'000'000'000;
  RateLimit limit_;
  std::int64_t tokens_;
  std::int64_t at_;
  std::int64_t refused_ = 0;
};

}  // namespace dse::gateway
