#include <gtest/gtest.h>

#include "dse/gateway/rate_limit.hpp"
#include "dse/gateway/reasons.hpp"

// § Gateway and § Security: how fast a session may send; § Market rules: the words of a refusal.

namespace dse::gateway {
namespace {

using Verdict = RateLimiter::Verdict;
constexpr std::int64_t kSecond = 1'000'000'000;

TEST(RateLimit, ABurstIsAllowedAndThenTheSustainedRate) {
  RateLimiter limiter(kFixRate, 0);
  for (int i = 0; i < 100; ++i) {
    ASSERT_EQ(limiter.message(0), Verdict::allowed) << i;
  }
  EXPECT_EQ(limiter.message(0), Verdict::refused);
  // 50 a second: one every 20 ms, and not one sooner.
  EXPECT_EQ(limiter.message((kSecond / 50) - 1), Verdict::refused);
  EXPECT_EQ(limiter.message(kSecond / 50), Verdict::allowed);
  EXPECT_EQ(limiter.message(kSecond / 50), Verdict::refused);
  // Over ten seconds at twice the rate, half get through.
  int allowed = 0;
  for (int i = 1; i <= 1000; ++i) {
    allowed += limiter.message(kSecond + (i * kSecond / 100)) == Verdict::allowed ? 1 : 0;
  }
  EXPECT_NEAR(allowed, 500 + 49, 2);
}

TEST(RateLimit, ASessionThatKeepsAtItIsLoggedOutAndOneThatPausesStartsOver) {
  RateLimiter limiter(kGuestRate, 0);  // 10 a second, 20 at once
  for (int i = 0; i < 20; ++i) {
    ASSERT_EQ(limiter.message(0), Verdict::allowed);
  }
  // Forty refusals are refusals; the forty-first is the end of the session.
  for (int i = 0; i < 40; ++i) {
    ASSERT_EQ(limiter.message(1), Verdict::refused) << i;
  }
  EXPECT_EQ(limiter.message(1), Verdict::log_out);

  // Another session refuses thirty, then stops for the two seconds its bucket takes to fill.
  RateLimiter patient(kGuestRate, 0);
  for (int i = 0; i < 50; ++i) {
    static_cast<void>(patient.message(0));
  }
  EXPECT_EQ(patient.message(2 * kSecond), Verdict::allowed);
  for (int i = 0; i < 19; ++i) {
    ASSERT_EQ(patient.message(2 * kSecond), Verdict::allowed);
  }
  for (int i = 0; i < 40; ++i) {
    ASSERT_EQ(patient.message(2 * kSecond), Verdict::refused) << "counted from nothing again";
  }
}

TEST(RateLimit, AClockThatStandsStillOrGoesBackGivesNothing) {
  RateLimiter limiter(kWebRate, 1000 * kSecond);
  for (int i = 0; i < 40; ++i) {
    ASSERT_EQ(limiter.message(1000 * kSecond), Verdict::allowed);
  }
  EXPECT_EQ(limiter.message(999 * kSecond), Verdict::refused);
  EXPECT_EQ(limiter.message(1000 * kSecond), Verdict::refused);
  EXPECT_EQ(limiter.message((1000 * kSecond) + (kSecond / 20)), Verdict::allowed);
}

// The texts are an interface: clients match on them (§ Market rules). Changing one is a versioned
// change.
TEST(Reasons, EveryReasonHasItsFixedText) {
  using wire::RejectReason;
  EXPECT_EQ(reason_text(RejectReason::NONE), "");
  EXPECT_EQ(reason_text(RejectReason::UNKNOWN_SYMBOL), "unknown symbol");
  EXPECT_EQ(reason_text(RejectReason::MARKET_CLOSED), "market closed");
  EXPECT_EQ(reason_text(RejectReason::SYMBOL_HALTED), "symbol halted");
  EXPECT_EQ(reason_text(RejectReason::INVALID_PRICE_INCREMENT), "invalid price increment");
  EXPECT_EQ(reason_text(RejectReason::INVALID_QUANTITY), "invalid quantity");
  EXPECT_EQ(reason_text(RejectReason::PRICE_OUTSIDE_BANDS), "price outside bands");
  EXPECT_EQ(reason_text(RejectReason::TIF_NOT_VALID_IN_PHASE), "TIF not valid in this phase");
  EXPECT_EQ(reason_text(RejectReason::DUPLICATE_CLIENT_ORDER_ID), "duplicate client order id");
  EXPECT_EQ(reason_text(RejectReason::UNKNOWN_ORDER), "unknown order");
  EXPECT_EQ(reason_text(RejectReason::TOO_LATE_TO_CANCEL), "too late to cancel");
  EXPECT_EQ(reason_text(RejectReason::EXCHANGE_BUSY), "exchange busy");
  EXPECT_EQ(reason_text(RejectReason::INSUFFICIENT_BUYING_POWER), "insufficient buying power");
  EXPECT_EQ(reason_text(RejectReason::INSUFFICIENT_SHARES), "insufficient shares");
  EXPECT_EQ(reason_text(RejectReason::ORDER_TOO_LARGE), "order too large");
  EXPECT_EQ(reason_text(RejectReason::RATE_LIMIT_EXCEEDED), "rate limit exceeded");
  EXPECT_EQ(reason_text(RejectReason::PROTOCOL_VERSION_MISMATCH), "protocol version mismatch");
  EXPECT_EQ(reason_text(RejectReason::TOO_MANY_OPEN_ORDERS), "too many open orders");
  EXPECT_EQ(reason_text(RejectReason::REQUEST_PENDING), "request pending");
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  EXPECT_EQ(reason_text(static_cast<RejectReason>(99)), "unknown reason");
}

}  // namespace
}  // namespace dse::gateway
