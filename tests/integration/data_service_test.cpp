#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <csignal>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/data/accounts.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "dse/data/reference.hpp"
#include "dse/data/rpc.hpp"
#include "dse/dds/topics.hpp"
#include "process.hpp"
#include "support.hpp"

// § Data service on real Fast DDS. Reference data reaches whoever joins, whenever.
// An engine gets the prices it starts from. The process does both, from the
// database it finds or seeds.

namespace dse::data {
namespace {

using dse::test::collect;
using dse::test::DdsLoopback;
using dse::test::eventually;
using test::Scratch;
using ::testing::HasSubstr;

/// Markets 1 and 2, with `count` instruments S000, S001, … in market 1 and one in market 2.
Seed many_instruments(int count) {
  Seed seed;
  seed.markets.push_back({.market_id = 1, .name = "main"});
  seed.markets.push_back({.market_id = 2,
                          .name = "night",
                          .schedule_kind = "real",
                          .closed_seconds = 100,
                          .pre_open_seconds = 20,
                          .continuous_seconds = 300,
                          .closing_call_seconds = 30,
                          .closing_cutoff_seconds = 10,
                          .max_gtc_days = 5,
                          .holidays = {2026'12'25, 2027'01'01}});
  for (int i = 0; i < count; ++i) {
    seed.instruments.push_back({.symbol = std::format("S{:03}", i),
                                .market_id = 1,
                                .display_name = std::format("Example {}", i),
                                .sector = "Technology",
                                .reference_price = 100'000 + (i * 100),
                                .volatility = 3000});
  }
  seed.instruments.push_back({.symbol = "NIGHT",
                              .market_id = 2,
                              .display_name = "Night Example",
                              .sector = "Energy",
                              .tier = 2,
                              .round_lot = 10,
                              .reference_price = 5'125,
                              .volatility = 7000,
                              .tick_table = {{0, 25}, {10'000, 500}}});
  return seed;
}

TEST(ReferenceData, ARecordCarriesEveryFieldOfItsMarketOrInstrument) {
  const Seed seed = many_instruments(1);
  const wire::ReferenceRecord market = to_wire(seed.markets[1], 1);
  EXPECT_EQ(market.kind(), wire::ReferenceKind::MARKET_RECORD);
  EXPECT_STREQ(market.id().c_str(), "2");
  EXPECT_EQ(market.revision(), 1U);
  const wire::Market& night = market.body().market();
  EXPECT_EQ(night.market_id(), 2);
  EXPECT_STREQ(night.name().c_str(), "night");
  EXPECT_EQ(night.max_gtc_days(), 5U);
  EXPECT_EQ(night.instruments(), 1U);
  EXPECT_EQ(night.schedule().kind(), wire::ScheduleKind::REAL);
  EXPECT_EQ(night.schedule().closed_seconds(), 100U);
  EXPECT_EQ(night.schedule().pre_open_seconds(), 20U);
  EXPECT_EQ(night.schedule().continuous_seconds(), 300U);
  EXPECT_EQ(night.schedule().closing_call_seconds(), 30U);
  EXPECT_EQ(night.schedule().closing_cutoff_seconds(), 10U);
  ASSERT_EQ(night.schedule().holidays().size(), 2U);
  EXPECT_EQ(night.schedule().holidays()[0], 2026'12'25U);
  const wire::ReferenceRecord main_record = to_wire(seed.markets[0], 40);
  EXPECT_EQ(main_record.body().market().schedule().kind(), wire::ScheduleKind::COMPRESSED);

  SeedInstrument changed = seed.instruments[1];
  changed.revision = 4;
  const wire::ReferenceRecord record = to_wire(changed);
  EXPECT_EQ(record.kind(), wire::ReferenceKind::INSTRUMENT_RECORD);
  EXPECT_STREQ(record.id().c_str(), "NIGHT");
  EXPECT_EQ(record.revision(), 4U);
  const wire::Instrument& instrument = record.body().instrument();
  EXPECT_STREQ(instrument.symbol().c_str(), "NIGHT");
  EXPECT_EQ(instrument.market_id(), 2);
  EXPECT_STREQ(instrument.display_name().c_str(), "Night Example");
  EXPECT_STREQ(instrument.sector().c_str(), "Energy");
  EXPECT_EQ(instrument.tier(), 2);
  EXPECT_EQ(instrument.round_lot(), 10U);
  EXPECT_EQ(instrument.reference_price(), 5'125);
  ASSERT_EQ(instrument.tick_table().size(), 2U);
  EXPECT_EQ(instrument.tick_table()[1].from_price(), 10'000);
  EXPECT_EQ(instrument.tick_table()[1].tick(), 500);

  // An instrument without a tick table of its own is published with the exchange's.
  const wire::ReferenceRecord plain_record = to_wire(seed.instruments[0]);
  const wire::Instrument& plain = plain_record.body().instrument();
  ASSERT_EQ(plain.tick_table().size(), 2U);
  EXPECT_EQ(plain.tick_table()[0].from_price(), 0);
  EXPECT_EQ(plain.tick_table()[0].tick(), 1);
  EXPECT_EQ(plain.tick_table()[1].from_price(), 10'000);
  EXPECT_EQ(plain.tick_table()[1].tick(), 100);
}

TEST(ReferenceData, EveryRecordReachesAParticipantThatJoinsAfterItWasPublished) {
  const DdsLoopback loopback;
  const auto service = loopback.join("data-service");
  auto writer = service->writer(dds::kReference).value();
  const Seed seed = many_instruments(40);
  EXPECT_EQ(publish_reference_data(writer, seed), 43U);

  // A gateway that starts later still gets all of it: the topic keeps each record's last sample.
  const auto gateway = loopback.join("gateway");
  auto reader = gateway->reader(dds::kReference).value();
  std::set<std::string> markets;
  std::set<std::string> instruments;
  for (const wire::ReferenceRecord& record : collect(reader, 43)) {
    (record.kind() == wire::ReferenceKind::MARKET_RECORD ? markets : instruments)
        .insert(record.id().c_str());
  }
  EXPECT_EQ(markets, (std::set<std::string>{"1", "2"}));
  EXPECT_EQ(instruments.size(), 41U);
  EXPECT_TRUE(instruments.contains("S039"));

  // A changed record replaces its old sample: one more arrives, with the new revision.
  SeedInstrument changed = seed.instruments[0];
  changed.reference_price = 123'400;
  changed.revision = 2;
  ASSERT_TRUE(writer.write(to_wire(changed)));
  const auto again = collect(reader, 1);
  ASSERT_EQ(again.size(), 1U);
  EXPECT_STREQ(again[0].id().c_str(), "S000");
  EXPECT_EQ(again[0].revision(), 2U);
  EXPECT_EQ(again[0].body().instrument().reference_price(), 123'400);
}

/// A data service's store and RPC server, and an engine that asks it.
struct Exchange {
  explicit Exchange(int instruments)
      : store(std::move(*Store::open(scratch.file()))),
        service(loopback.join("data-service")),
        engine(loopback.join("engine")) {
    const Seed seed = many_instruments(instruments);
    EXPECT_TRUE(store->write_now(
        [&seed](Database& database) { return load_seed(database, seed).transform([](bool) {}); }));
    server = RpcServer::create(*service, *store, 3).value();
    const std::vector<std::string> partition{dds::shard_partition(3)};
    requests = engine->writer(dds::kRpcRequests, partition.front()).value();
    replies = engine->reader(dds::kRpcReplies, partition).value();
    if (!eventually([&] {
          return server->askers() == 1 && server->listeners() == 1 && requests.matched() == 1 &&
                 replies.matched() == 1;
        })) {
      throw std::runtime_error("the engine and the data service did not match");
    }
  }

  wire::ServiceReply ask(const wire::ServiceRequest& request) {
    EXPECT_TRUE(requests.write(request));
    wire::ServiceReply reply;
    bool answered = false;
    EXPECT_TRUE(eventually([&] {
      server->poll();
      replies.take([&](const wire::ServiceReply& got) {
        reply = got;
        answered = true;
      });
      return answered;
    }));
    return reply;
  }

  static wire::ServiceRequest last_prices(std::uint16_t market, const std::string& after,
                                          std::uint64_t correlation) {
    wire::LastPricesRequest body;
    body.market_id(market);
    body.after_symbol(after);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(correlation);
    request.body().last_prices(body);
    return request;
  }

  static wire::ServiceRequest account_change(wire::AccountAction action, std::uint64_t key,
                                             std::uint64_t account = 0, std::uint64_t other = 0) {
    wire::AccountChangeRequest body;
    body.action(action);
    body.request_key(key);
    body.account_id(account);
    body.other_account_id(other);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(key);
    request.body().account_change(body);
    return request;
  }

  static wire::ServiceRequest lease(wire::LeaseAction action, std::uint64_t account,
                                    std::uint64_t gateway, std::uint64_t instead_of = 0) {
    wire::LeaseRequest body;
    body.instead_of_gateway_id(instead_of);
    body.action(action);
    body.account_id(account);
    body.gateway_id(gateway);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(gateway);
    request.body().lease(body);
    return request;
  }

  static wire::ServiceRequest credential_change(wire::CredentialAction action, std::uint64_t key,
                                                std::uint64_t account,
                                                const std::string& secret = "") {
    wire::CredentialChangeRequest body;
    body.action(action);
    body.request_key(key);
    body.account_id(account);
    body.secret(secret);
    body.label("bot");
    body.scope(wire::TokenScope::SCOPE_READ);
    body.cancel_on_disconnect(true);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(key);
    request.body().credential_change(body);
    return request;
  }

  static wire::ServiceRequest credential_check(wire::CredentialKind kind,
                                               const std::string& identity,
                                               const std::string& secret) {
    wire::CredentialCheckRequest body;
    body.kind(kind);
    body.identity(identity);
    body.secret(secret);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(3);
    request.body().credential_check(body);
    return request;
  }

  static wire::ServiceRequest history(wire::HistoryKind kind, const std::string& symbol,
                                      std::uint32_t interval = 0, std::uint64_t account = 0,
                                      std::uint64_t cursor = 0) {
    wire::HistoryRequest body;
    body.kind(kind);
    body.symbol(symbol);
    body.interval_seconds(interval);
    body.account_id(account);
    body.cursor(cursor);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(5);
    request.body().history(body);
    return request;
  }

  static wire::ServiceRequest leaderboard(wire::LeaderboardPeriod period, std::uint64_t own = 0) {
    wire::LeaderboardRequest body;
    body.period(period);
    body.account_id(own);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(6);
    request.body().leaderboard(body);
    return request;
  }

  static wire::ServiceRequest account_load(std::uint64_t account, const std::string& after = "") {
    wire::AccountLoadRequest body;
    body.account_id(account);
    body.after_symbol(after);
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(77);
    request.correlation_id(1);
    request.body().account_load(body);
    return request;
  }

  Scratch scratch;
  DdsLoopback loopback;
  std::unique_ptr<Store> store;
  std::unique_ptr<dds::Participant> service;
  std::unique_ptr<dds::Participant> engine;
  std::unique_ptr<RpcServer> server;
  dds::Writer<wire::ServiceRequest> requests;
  dds::Reader<wire::ServiceReply> replies;
};

TEST(Rpc, AnEngineGetsItsMarketsPricesInPagesBySymbol) {
  Exchange exchange(70);
  const wire::ServiceReply first = exchange.ask(Exchange::last_prices(1, "", 501));
  EXPECT_EQ(first.protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_EQ(first.requester_id(), 77U);
  EXPECT_EQ(first.correlation_id(), 501U);
  ASSERT_EQ(first.status(), wire::RpcStatus::RPC_OK);
  const wire::LastPricesPage& page = first.body().last_prices();
  ASSERT_EQ(page.prices().size(), 64U);
  EXPECT_FALSE(page.last_page());
  EXPECT_STREQ(page.prices()[0].symbol().c_str(), "S000");
  EXPECT_EQ(page.prices()[0].previous_close(), 100'000) << "its reference price until it trades";
  EXPECT_EQ(page.prices()[0].last(), 0) << "no trade yet";
  EXPECT_STREQ(page.prices()[63].symbol().c_str(), "S063");

  const wire::ServiceReply second = exchange.ask(Exchange::last_prices(1, "S063", 502));
  ASSERT_EQ(second.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(second.body().last_prices().prices().size(), 6U);
  EXPECT_TRUE(second.body().last_prices().last_page());
  EXPECT_STREQ(second.body().last_prices().prices()[5].symbol().c_str(), "S069");
  EXPECT_EQ(second.body().last_prices().prices()[5].previous_close(), 106'900);

  // The other market's symbols are its own; past the last symbol there is an empty last page.
  const wire::ServiceReply night = exchange.ask(Exchange::last_prices(2, "", 503));
  ASSERT_EQ(night.body().last_prices().prices().size(), 1U);
  EXPECT_STREQ(night.body().last_prices().prices()[0].symbol().c_str(), "NIGHT");
  EXPECT_TRUE(night.body().last_prices().last_page());
  const wire::ServiceReply past = exchange.ask(Exchange::last_prices(1, "S069", 504));
  EXPECT_EQ(past.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(past.body().last_prices().prices().empty());
  EXPECT_TRUE(past.body().last_prices().last_page());
}

TEST(Rpc, OnceASymbolHasMarketDataItsPricesAreWhatThatLastSaid) {
  Exchange exchange(3);
  ASSERT_TRUE(exchange.store->write_now([](Database& database) -> std::expected<void, std::string> {
    auto ledger = Ledger::on(database);
    if (!ledger) {
      return std::unexpected(ledger.error());
    }
    return ledger->apply(Prices{.market_id = 1,
                                .stream_seq = 8,
                                .symbol = "S001",
                                .time = 50,
                                .last = 101'500,
                                .previous_close = 100'700});
  }));
  const wire::ServiceReply reply = exchange.ask(Exchange::last_prices(1, "", 1));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  const auto& prices = reply.body().last_prices().prices();
  ASSERT_EQ(prices.size(), 3U);
  EXPECT_EQ(prices[0].last(), 0) << "S000 has not traded";
  EXPECT_EQ(prices[0].previous_close(), 100'000);
  EXPECT_STREQ(prices[1].symbol().c_str(), "S001");
  EXPECT_EQ(prices[1].last(), 101'500);
  EXPECT_EQ(prices[1].previous_close(), 100'700);
}

TEST(Rpc, AMarketOfExactlyOnePageIsOneLastPage) {
  Exchange exchange(64);
  const wire::ServiceReply reply = exchange.ask(Exchange::last_prices(1, "", 1));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(reply.body().last_prices().prices().size(), 64U);
  EXPECT_TRUE(reply.body().last_prices().last_page());
}

TEST(Rpc, WhatCannotBeAnsweredIsAnsweredWithWhy) {
  Exchange exchange(2);
  const wire::ServiceReply unknown = exchange.ask(Exchange::last_prices(9, "", 601));
  EXPECT_EQ(unknown.status(), wire::RpcStatus::RPC_NOT_FOUND);
  EXPECT_EQ(unknown.correlation_id(), 601U);
  EXPECT_EQ(unknown.body()._d(), wire::RpcKind::LAST_PRICES) << "a body of the kind asked";

  wire::ServiceRequest old = Exchange::last_prices(1, "", 602);
  old.protocol_version(wire::PROTOCOL_VERSION + 1);
  const wire::ServiceReply mismatch = exchange.ask(old);
  EXPECT_EQ(mismatch.status(), wire::RpcStatus::RPC_VERSION_MISMATCH);
  EXPECT_EQ(mismatch.protocol_version(), wire::PROTOCOL_VERSION);
  EXPECT_TRUE(mismatch.body().last_prices().prices().empty());
  EXPECT_EQ(exchange.server->refused_replies(), 0U);
}

TEST(Rpc, TheSameRequestAgainGetsTheSameAnswer) {
  Exchange exchange(70);
  const wire::ServiceRequest request = Exchange::last_prices(1, "S010", 700);
  const wire::ServiceReply first = exchange.ask(request);
  const wire::ServiceReply again = exchange.ask(request);
  EXPECT_TRUE(first == again);
  EXPECT_EQ(first.body().last_prices().prices().size(), 59U);
}

// --- accounts ------------------------------------------------------------------------

TEST(Rpc, AGatewayMakesAGuestLoadsItResetsItAndIsToldOfTheReset) {
  Exchange exchange(70);
  const std::vector<std::string> partition{dds::shard_partition(3)};
  auto events = exchange.engine->reader(dds::kAccountEvents, partition).value();
  ASSERT_TRUE(eventually([&] { return events.matched() == 1; }));

  const wire::ServiceReply made =
      exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, 41));
  ASSERT_EQ(made.status(), wire::RpcStatus::RPC_OK);
  const std::uint64_t account = made.body().account_change().account_id();
  EXPECT_EQ(account, static_cast<std::uint64_t>(kFirstAccountId));
  EXPECT_FALSE(made.body().account_change().existed());
  // Asked again (the answer was lost, say): the same account, not another.
  const wire::ServiceReply again =
      exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, 41));
  EXPECT_TRUE(again == made);

  wire::ServiceReply loaded = exchange.ask(Exchange::account_load(account));
  ASSERT_EQ(loaded.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(loaded.body().account().account_id(), account);
  EXPECT_EQ(loaded.body().account().kind(), wire::AccountKind::GUEST);
  EXPECT_EQ(loaded.body().account().cash(), kStartingBalance);
  EXPECT_EQ(loaded.body().account().self_trade_prevention(),
            wire::SelfTradePrevention::CANCEL_NEWEST);
  EXPECT_STREQ(loaded.body().account().display_name().c_str(), guest_name(41).c_str());
  EXPECT_TRUE(loaded.body().account().positions().empty());
  EXPECT_TRUE(loaded.body().account().last_page());

  // It buys one share of each of the 70 symbols: more positions than a page holds.
  ASSERT_TRUE(
      exchange.store->write_now([&](Database& database) -> std::expected<void, std::string> {
        auto ledger = Ledger::on(database);
        if (!ledger) {
          return std::unexpected(ledger.error());
        }
        for (int i = 0; i < 70; ++i) {
          Execution e;
          e.market_id = 1;
          e.report_seq = i + 1;
          e.account_id = static_cast<std::int64_t>(account);
          e.order_id = i + 1;
          e.exec_type = code::kTrade;
          e.symbol = std::format("S{:03}", i);
          e.last_quantity = 1;
          e.last_price = 100'000;
          e.trade_id = i + 1;
          if (auto applied = ledger->apply(e); !applied) {
            return std::unexpected(applied.error());
          }
        }
        return {};
      }));
  loaded = exchange.ask(Exchange::account_load(account));
  ASSERT_EQ(loaded.body().account().positions().size(), 64U);
  EXPECT_FALSE(loaded.body().account().last_page());
  EXPECT_EQ(loaded.body().account().cash(), kStartingBalance - (std::int64_t{70} * 100'000));
  // It says how far the market's reports are in that.
  ASSERT_EQ(loaded.body().account().counted().size(), 1U);
  EXPECT_EQ(loaded.body().account().counted()[0].market_id(), 1);
  EXPECT_EQ(loaded.body().account().counted()[0].report_seq(), 70U);
  EXPECT_STREQ(loaded.body().account().positions()[63].symbol().c_str(), "S063");
  loaded = exchange.ask(Exchange::account_load(account, "S063"));
  ASSERT_EQ(loaded.body().account().positions().size(), 6U);
  EXPECT_TRUE(loaded.body().account().last_page());
  EXPECT_EQ(loaded.body().account().positions()[5].quantity(), 1);

  // Reset: committed when it is answered, and the gateways are told.
  const wire::ServiceReply reset =
      exchange.ask(Exchange::account_change(wire::AccountAction::RESET, 42, account));
  ASSERT_EQ(reset.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(exchange.server->account_changes(), 3U);
  EXPECT_EQ(exchange.server->publish_events(), 1U);
  const auto told = collect(events, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].kind(), wire::AccountEventKind::ACCOUNT_RESET);
  EXPECT_EQ(told[0].account_id(), account);
  EXPECT_EQ(told[0].event_seq(), 1U);
  EXPECT_EQ(exchange.server->publish_events(), 0U) << "an event is published once";
  loaded = exchange.ask(Exchange::account_load(account));
  EXPECT_EQ(loaded.body().account().cash(), kStartingBalance);
  EXPECT_TRUE(loaded.body().account().positions().empty());
  EXPECT_EQ(exchange.store->read([](Database& database) { return ledger_is_consistent(database); }),
            true);
}

TEST(Rpc, AGuestSignsInWithGitHubAndAnotherIsMergedIntoTheAccount) {
  Exchange exchange(2);
  const std::vector<std::string> partition{dds::shard_partition(3)};
  auto events = exchange.engine->reader(dds::kAccountEvents, partition).value();
  ASSERT_TRUE(eventually([&] { return events.matched() == 1; }));
  const auto guest = [&](std::uint64_t key) {
    return exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, key))
        .body()
        .account_change()
        .account_id();
  };
  const auto sign_in = [&](std::uint64_t key, std::uint64_t guest_id) {
    wire::ServiceRequest request =
        Exchange::account_change(wire::AccountAction::SIGN_IN_GITHUB, key, guest_id);
    request.body().account_change().github_id(583231);
    request.body().account_change().github_login("octocat");
    return exchange.ask(request);
  };

  // The first sign-in makes the guest the GitHub account.
  const std::uint64_t first = guest(1);
  wire::ServiceReply signed_in = sign_in(2, first);
  ASSERT_EQ(signed_in.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(signed_in.body().account_change().account_id(), first);
  EXPECT_FALSE(signed_in.body().account_change().existed());
  wire::ServiceReply loaded = exchange.ask(Exchange::account_load(first));
  EXPECT_EQ(loaded.body().account().kind(), wire::AccountKind::GITHUB);
  EXPECT_STREQ(loaded.body().account().display_name().c_str(), "octocat");

  // On another device, as another guest: the account is found, and the guest merged into it.
  const std::uint64_t second = guest(3);
  signed_in = sign_in(4, second);
  EXPECT_EQ(signed_in.body().account_change().account_id(), first);
  EXPECT_TRUE(signed_in.body().account_change().existed());
  wire::ServiceRequest merge =
      Exchange::account_change(wire::AccountAction::MERGE, 5, second, first);
  merge.body().account_change().keep(wire::MergeKeep::KEEP_BOTH);
  const wire::ServiceReply merged = exchange.ask(merge);
  ASSERT_EQ(merged.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(merged.body().account_change().account_id(), first);
  loaded = exchange.ask(Exchange::account_load(first));
  EXPECT_EQ(loaded.body().account().cash(), 2 * kStartingBalance);
  EXPECT_EQ(exchange.ask(Exchange::account_load(second)).status(), wire::RpcStatus::RPC_NOT_FOUND);

  EXPECT_EQ(exchange.server->publish_events(), 2U);
  const auto told = collect(events, 2);
  ASSERT_EQ(told.size(), 2U);
  EXPECT_EQ(told[0].kind(), wire::AccountEventKind::ACCOUNT_CHANGED);
  EXPECT_EQ(told[0].account_id(), first);
  EXPECT_EQ(told[0].other_account_id(), second);
  EXPECT_EQ(told[1].kind(), wire::AccountEventKind::ACCOUNT_MERGED);
  EXPECT_EQ(told[1].account_id(), second);
  EXPECT_EQ(told[1].other_account_id(), first);
}

TEST(Rpc, AnAccountChangeThatCannotBeMadeIsAnsweredWithWhy) {
  Exchange exchange(2);
  EXPECT_EQ(exchange.ask(Exchange::account_load(5)).status(), wire::RpcStatus::RPC_NOT_FOUND);
  EXPECT_EQ(exchange.ask(Exchange::account_change(wire::AccountAction::RESET, 1, 5)).status(),
            wire::RpcStatus::RPC_NOT_FOUND);
  EXPECT_EQ(exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, 0)).status(),
            wire::RpcStatus::RPC_INVALID)
      << "a change has a key";
  const wire::ServiceReply sign_in =
      exchange.ask(Exchange::account_change(wire::AccountAction::SIGN_IN_GITHUB, 2));
  EXPECT_EQ(sign_in.status(), wire::RpcStatus::RPC_INVALID) << "no GitHub user";
  EXPECT_EQ(sign_in.body()._d(), wire::RpcKind::ACCOUNT_CHANGE);
  // An action of a later version of the contract.
  wire::ServiceRequest later = Exchange::account_change(wire::AccountAction::RESET, 3, 5);
  // A number that has no name in this build, on purpose.
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  later.body().account_change().action(static_cast<wire::AccountAction>(99));
  EXPECT_EQ(exchange.ask(later).status(), wire::RpcStatus::RPC_INVALID);
  EXPECT_EQ(exchange.server->publish_events(), 0U);
}

// --- leases and credentials ------------------------------------------------------------

TEST(Rpc, AnAccountIsOneGatewaysAtATimeAndTheHolderIsToldWhenAnotherWantsIt) {
  Exchange exchange(2);
  const std::vector<std::string> partition{dds::shard_partition(3)};
  auto events = exchange.engine->reader(dds::kAccountEvents, partition).value();
  ASSERT_TRUE(eventually([&] { return events.matched() == 1; }));
  const std::uint64_t account =
      exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, 1))
          .body()
          .account_change()
          .account_id();

  const wire::ServiceReply first =
      exchange.ask(Exchange::lease(wire::LeaseAction::ACQUIRE, account, 501));
  ASSERT_EQ(first.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(first.body().lease().granted());
  EXPECT_EQ(first.body().lease().holder_gateway_id(), 501U);
  const std::int64_t expires = first.body().lease().expires_at();
  EXPECT_GT(expires, 1'700'000'000'000'000'000) << "Unix nanoseconds";

  const wire::ServiceReply second =
      exchange.ask(Exchange::lease(wire::LeaseAction::ACQUIRE, account, 502, 501));
  ASSERT_EQ(second.status(), wire::RpcStatus::RPC_OK);
  EXPECT_FALSE(second.body().lease().granted());
  EXPECT_EQ(second.body().lease().holder_gateway_id(), 501U);
  EXPECT_EQ(second.body().lease().expires_at(), expires);
  EXPECT_EQ(exchange.server->publish_events(), 1U);
  const auto told = collect(events, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].kind(), wire::AccountEventKind::LEASE_KICK);
  EXPECT_EQ(told[0].account_id(), account);
  EXPECT_EQ(told[0].gateway_id(), 501U);

  // The holder lets go, and the account is the other's.
  EXPECT_EQ(exchange.ask(Exchange::lease(wire::LeaseAction::RELEASE, account, 501))
                .body()
                .lease()
                .holder_gateway_id(),
            0U);
  const wire::ServiceReply third =
      exchange.ask(Exchange::lease(wire::LeaseAction::ACQUIRE, account, 502));
  EXPECT_TRUE(third.body().lease().granted());
  EXPECT_EQ(third.body().lease().holder_gateway_id(), 502U);

  EXPECT_EQ(exchange.ask(Exchange::lease(wire::LeaseAction::ACQUIRE, 5, 501)).status(),
            wire::RpcStatus::RPC_NOT_FOUND);
  EXPECT_EQ(exchange.ask(Exchange::lease(wire::LeaseAction::ACQUIRE, account, 0)).status(),
            wire::RpcStatus::RPC_INVALID);
}

TEST(Rpc, CredentialsAreMadeCheckedListedAndRevoked) {
  const std::string password = "FAKE-password-0123456789";
  const std::string token = "dse_FAKEFAKE_0123456789abcdefghijklmnopqrstuv";
  Exchange exchange(2);
  const std::uint64_t account =
      exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, 1))
          .body()
          .account_change()
          .account_id();

  const wire::ServiceReply made = exchange.ask(Exchange::credential_change(
      wire::CredentialAction::CREATE_FIX_CREDENTIAL, 10, account, password));
  ASSERT_EQ(made.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(made.body().credentials().credentials().size(), 1U);
  const wire::CredentialInfo fix = made.body().credentials().credentials()[0];
  EXPECT_EQ(fix.kind(), wire::CredentialKind::FIX_LOGON);
  EXPECT_THAT(std::string(fix.identity().c_str()), ::testing::StartsWith("DSE-"));
  EXPECT_STREQ(fix.label().c_str(), "bot");
  EXPECT_TRUE(fix.cancel_on_disconnect());
  EXPECT_EQ(fix.scope(), wire::TokenScope::SCOPE_TRADE) << "a FIX credential trades";
  ASSERT_EQ(exchange
                .ask(Exchange::credential_change(wire::CredentialAction::CREATE_API_TOKEN, 11,
                                                 account, token))
                .status(),
            wire::RpcStatus::RPC_OK);

  // A FIX logon and a token, right and wrong: wrong is an answer, not an error.
  wire::ServiceReply checked = exchange.ask(Exchange::credential_check(
      wire::CredentialKind::FIX_LOGON, fix.identity().c_str(), password));
  ASSERT_EQ(checked.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(checked.body().credential_check().valid());
  EXPECT_EQ(checked.body().credential_check().account_id(), account);
  EXPECT_EQ(checked.body().credential_check().credential_id(), fix.credential_id());
  EXPECT_TRUE(checked.body().credential_check().cancel_on_disconnect());
  checked = exchange.ask(Exchange::credential_check(wire::CredentialKind::FIX_LOGON,
                                                    fix.identity().c_str(), password + "x"));
  ASSERT_EQ(checked.status(), wire::RpcStatus::RPC_OK);
  EXPECT_FALSE(checked.body().credential_check().valid());
  EXPECT_EQ(checked.body().credential_check().account_id(), 0U);
  checked = exchange.ask(Exchange::credential_check(wire::CredentialKind::API_TOKEN, "", token));
  EXPECT_TRUE(checked.body().credential_check().valid());
  EXPECT_EQ(checked.body().credential_check().scope(), wire::TokenScope::SCOPE_READ);
  EXPECT_EQ(checked.body().credential_check().account_id(), account);

  // Listed oldest first, with when each was last used.
  exchange.store->flush();
  const wire::ServiceReply listed = exchange.ask(
      Exchange::credential_change(wire::CredentialAction::LIST_CREDENTIALS, 0, account));
  ASSERT_EQ(listed.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(listed.body().credentials().credentials().size(), 2U);
  EXPECT_TRUE(listed.body().credentials().last_page());
  EXPECT_EQ(listed.body().credentials().credentials()[0].credential_id(), fix.credential_id());
  EXPECT_GT(listed.body().credentials().credentials()[0].last_used_at(), 0);
  EXPECT_STREQ(listed.body().credentials().credentials()[1].identity().c_str(), "dse_FAKEFAKE");

  // Revoked, it logs nobody on.
  wire::ServiceRequest revoke =
      Exchange::credential_change(wire::CredentialAction::REVOKE_CREDENTIAL, 0, account);
  revoke.body().credential_change().credential_id(fix.credential_id());
  const wire::ServiceReply revoked = exchange.ask(revoke);
  ASSERT_EQ(revoked.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(revoked.body().credentials().credentials()[0].revoked());
  checked = exchange.ask(Exchange::credential_check(wire::CredentialKind::FIX_LOGON,
                                                    fix.identity().c_str(), password));
  EXPECT_FALSE(checked.body().credential_check().valid());

  EXPECT_EQ(exchange
                .ask(Exchange::credential_change(wire::CredentialAction::CREATE_FIX_CREDENTIAL, 12,
                                                 account, "FAKE-short"))
                .status(),
            wire::RpcStatus::RPC_INVALID);
  EXPECT_EQ(exchange
                .ask(Exchange::credential_change(wire::CredentialAction::CREATE_FIX_CREDENTIAL, 13,
                                                 5, password))
                .status(),
            wire::RpcStatus::RPC_NOT_FOUND);
}

// --- history ---------------------------------------------------------------------------

TEST(Rpc, HistoryAndOrderStatusAreServedNewestFirstInPages) {
  constexpr std::int64_t kStart = 1'800'000'000'000'000'000;
  constexpr std::int64_t kMinute = 60'000'000'000;
  Exchange exchange(2);
  // 100 prints of S000, one a minute, and 70 orders of account 42, each accepted.
  ASSERT_TRUE(
      exchange.store->write_now([&](Database& database) -> std::expected<void, std::string> {
        auto ledger = Ledger::on(database);
        if (!ledger) {
          return std::unexpected(ledger.error());
        }
        for (std::int64_t i = 1; i <= 100; ++i) {
          if (auto applied = ledger->apply(Print{.market_id = 1,
                                                 .stream_seq = i,
                                                 .trade_id = i,
                                                 .symbol = "S000",
                                                 .time = kStart + (i * kMinute),
                                                 .price = 100'000 + (i * 100),
                                                 .quantity = 10,
                                                 .aggressor = 1,
                                                 .condition = 1});
              !applied) {
            return applied;
          }
        }
        for (std::int64_t i = 1; i <= 70; ++i) {
          Execution e;
          e.market_id = 1;
          e.report_seq = i;
          e.time = kStart + i;
          e.gateway_id = 9;
          e.account_id = 42;
          e.client_order_id = 1000 + i;
          e.order_id = i;
          e.exec_type = code::kOrderAccepted;
          e.symbol = "S000";
          e.price = 100'000;
          e.quantity = 5;
          e.leaves_quantity = 5;
          if (auto applied = ledger->apply(e); !applied) {
            return std::unexpected(applied.error());
          }
        }
        return {};
      }));

  // Candles of a minute: the newest 64, then the rest.
  wire::ServiceReply reply =
      exchange.ask(Exchange::history(wire::HistoryKind::CANDLES, "S000", 60));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(reply.body().history().rows()._d(), wire::HistoryKind::CANDLES);
  ASSERT_EQ(reply.body().history().rows().candles().size(), 64U);
  EXPECT_EQ(reply.body().history().rows().candles()[0].start_time(), kStart + (100 * kMinute));
  EXPECT_EQ(reply.body().history().rows().candles()[0].close(), 110'000);
  EXPECT_EQ(reply.body().history().rows().candles()[0].volume(), 10);
  const std::uint64_t next = reply.body().history().next_cursor();
  ASSERT_NE(next, 0U);
  reply = exchange.ask(Exchange::history(wire::HistoryKind::CANDLES, "S000", 60, 0, next));
  EXPECT_EQ(reply.body().history().rows().candles().size(), 36U);
  EXPECT_EQ(reply.body().history().next_cursor(), 0U);
  EXPECT_EQ(exchange.ask(Exchange::history(wire::HistoryKind::CANDLES, "S000", 7)).status(),
            wire::RpcStatus::RPC_INVALID)
      << "not an interval that is kept";

  // Trading days are candles too, under their own kind.
  reply = exchange.ask(Exchange::history(wire::HistoryKind::DAY_STATS, "S000"));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(reply.body().history().rows()._d(), wire::HistoryKind::DAY_STATS);
  ASSERT_FALSE(reply.body().history().rows().candles().empty());
  std::int64_t volume = 0;
  for (const wire::Candle& day : reply.body().history().rows().candles()) {
    volume += day.volume();
  }
  EXPECT_EQ(volume, 1000);

  reply = exchange.ask(Exchange::history(wire::HistoryKind::TRADES, "S000"));
  ASSERT_EQ(reply.body().history().rows().trades().size(), 64U);
  EXPECT_EQ(reply.body().history().rows().trades()[0].trade_id(), 100U);
  EXPECT_EQ(reply.body().history().rows().trades()[0].aggressor(), wire::Side::SELL);
  EXPECT_EQ(reply.body().history().rows().trades()[0].condition(),
            wire::TradeCondition::OPENING_CROSS);
  EXPECT_EQ(reply.body().history().next_cursor(), 37U);

  // An account's executions, a full page of them in one reply, and its orders.
  reply = exchange.ask(Exchange::history(wire::HistoryKind::EXECUTIONS, "", 0, 42));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(reply.body().history().rows().executions().size(), 64U);
  const wire::ExecutionReport& newest = reply.body().history().rows().executions()[0];
  EXPECT_EQ(newest.report_seq(), 70U);
  EXPECT_EQ(newest.account_id(), 42U);
  EXPECT_EQ(newest.client_order_id(), 1070U);
  EXPECT_EQ(newest.leaves_quantity(), 5);
  EXPECT_STREQ(newest.symbol().c_str(), "S000");
  EXPECT_EQ(exchange.ask(Exchange::history(wire::HistoryKind::EXECUTIONS, "")).status(),
            wire::RpcStatus::RPC_INVALID)
      << "executions are an account's";

  wire::OrderStatusRequest orders;
  orders.account_id(42);
  orders.open_only(true);
  wire::ServiceRequest status = Exchange::account_load(42);
  status.body().order_status(orders);
  reply = exchange.ask(status);
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(reply.body().order_status().orders().size(), 64U);
  EXPECT_EQ(reply.body().order_status().orders()[0].order_id(), 1U);
  EXPECT_EQ(reply.body().order_status().next_cursor(), 64U);
  ASSERT_EQ(reply.body().order_status().counted().size(), 1U);
  orders.cursor(64);
  status.body().order_status(orders);
  reply = exchange.ask(status);
  EXPECT_EQ(reply.body().order_status().orders().size(), 6U);
  EXPECT_EQ(reply.body().order_status().next_cursor(), 0U);
}

TEST(Rpc, TheLeaderboardIsTheBoardAsLastWorkedOutWithTheAskersOwnPlace) {
  Exchange exchange(2);
  const auto guest = [&](std::uint64_t key) {
    return exchange.ask(Exchange::account_change(wire::AccountAction::CREATE_GUEST, key))
        .body()
        .account_change()
        .account_id();
  };
  const std::uint64_t first = guest(1);
  const std::uint64_t second = guest(2);
  // Before it is worked out: an empty board, not an error.
  wire::ServiceReply reply =
      exchange.ask(Exchange::leaderboard(wire::LeaderboardPeriod::PERIOD_ALL));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  EXPECT_TRUE(reply.body().leaderboard().rows().empty());
  EXPECT_EQ(reply.body().leaderboard().computed_at(), 0);

  // Both buy a share of S000 at its reference price of $10; then it trades at $12.
  ASSERT_TRUE(
      exchange.store->write_now([&](Database& database) -> std::expected<void, std::string> {
        auto ledger = Ledger::on(database);
        if (!ledger) {
          return std::unexpected(ledger.error());
        }
        std::int64_t seq = 0;
        for (const std::uint64_t account : {first, second}) {
          Execution e;
          e.market_id = 1;
          e.report_seq = ++seq;
          e.account_id = static_cast<std::int64_t>(account);
          e.order_id = seq;
          e.exec_type = code::kTrade;
          e.symbol = "S000";
          e.last_quantity = account == first ? 1000 : 100;
          e.last_price = 100'000;
          e.trade_id = seq;
          if (auto applied = ledger->apply(e); !applied) {
            return std::unexpected(applied.error());
          }
        }
        if (auto priced = ledger->apply(Prices{.market_id = 1,
                                               .stream_seq = 1,
                                               .symbol = "S000",
                                               .time = 5,
                                               .last = 120'000,
                                               .previous_close = 100'000});
            !priced) {
          return priced;
        }
        return refresh_leaderboard(database, 1'800'000'000'000'000'000);
      }));

  reply = exchange.ask(Exchange::leaderboard(wire::LeaderboardPeriod::PERIOD_ALL, second));
  ASSERT_EQ(reply.status(), wire::RpcStatus::RPC_OK);
  const wire::LeaderboardPage& board = reply.body().leaderboard();
  ASSERT_EQ(board.rows().size(), 2U);
  EXPECT_EQ(board.rows()[0].rank(), 1U);
  EXPECT_EQ(board.rows()[0].account_id(), first);
  EXPECT_EQ(board.rows()[0].kind(), wire::AccountKind::GUEST);
  EXPECT_STREQ(board.rows()[0].display_name().c_str(), guest_name(1).c_str());
  EXPECT_EQ(board.rows()[0].equity(), kStartingBalance + 20'000'000);
  EXPECT_EQ(board.rows()[0].return_bp(), 200) << "$2,000 on $100,000";
  EXPECT_EQ(board.own().rank(), 2U);
  EXPECT_EQ(board.own().account_id(), second);
  EXPECT_EQ(board.own().return_bp(), 20);
  EXPECT_EQ(board.accounts(), 2U);
  EXPECT_EQ(board.computed_at(), 1'800'000'000'000'000'000);

  // Over the day both were marked just now.
  reply = exchange.ask(Exchange::leaderboard(wire::LeaderboardPeriod::PERIOD_DAY));
  ASSERT_EQ(reply.body().leaderboard().rows().size(), 2U);
  EXPECT_EQ(reply.body().leaderboard().rows()[0].return_bp(), 0);
  EXPECT_EQ(reply.body().leaderboard().own().rank(), 0U) << "nobody asked for their own place";
}

// --- the process -------------------------------------------------------------------

/// Asks until it is answered. That each end has found the other does not say
/// that the service's writer of answers has found this reader yet, and an
/// answer written before that is not sent; a request asked again is answered
/// the same. Without an answer the test fails and the reply is `RPC_BUSY`.
wire::ServiceReply ask_until_answered(dds::Writer<wire::ServiceRequest>& requests,
                                      dds::Reader<wire::ServiceReply>& replies,
                                      const wire::ServiceRequest& request) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    EXPECT_TRUE(requests.write(request));
    for (const wire::ServiceReply& reply : collect(replies, 1, std::chrono::seconds(1))) {
      if (reply.correlation_id() == request.correlation_id()) {
        return reply;
      }
    }
  }
  ADD_FAILURE() << "no answer to request " << request.correlation_id();
  wire::ServiceReply none;
  none.status(wire::RpcStatus::RPC_BUSY);
  return none;
}

/// `dse-data-service` running in a data directory of the test's, with a
/// discovery server of its own, and a gateway beside it on the same domain.
struct Running {
  explicit Running(const Scratch& scratch, std::map<std::string, std::string> settings = {})
      : health_port(dse::test::free_port()) {
    settings.try_emplace("DSE_DISCOVERY", "127.0.0.1:" + std::to_string(dse::test::free_port()));
    const std::string discovery = settings.at("DSE_DISCOVERY");
    settings.try_emplace("DSE_DOMAIN_ID", std::to_string(dse::test::own_domain()));
    settings.try_emplace("DSE_DATA_DIR", scratch.directory().string());
    settings.try_emplace("DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed");
    settings.try_emplace("DSE_DISCOVERY_SERVER", discovery);
    settings.try_emplace("DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health_port));
    process = std::make_unique<dse::test::Process>(DSE_DATA_SERVICE_BINARY,
                                                   std::vector<std::string>{}, settings);
    dds::ParticipantOptions options;
    options.name = "gateway";
    options.domain_id = static_cast<std::uint32_t>(std::stoul(settings.at("DSE_DOMAIN_ID")));
    options.discovery = {SocketAddress{
        .host = "127.0.0.1",
        .port = static_cast<std::uint16_t>(std::stoi(discovery.substr(discovery.find(':') + 1)))}};
    gateway = DdsLoopback::join(std::move(options));
  }

  [[nodiscard]] bool ready() const {
    return eventually([this] {
      const auto health =
          http_get({.host = "127.0.0.1", .port = health_port}, "/health", std::chrono::seconds(2));
      return health && health->status == 200;
    });
  }

  /// How many markets and instruments the service publishes.
  [[nodiscard]] std::pair<std::size_t, std::size_t> published(std::size_t expected) const {
    auto reader = gateway->reader(dds::kReference).value();
    std::size_t markets = 0;
    std::size_t instruments = 0;
    for (const wire::ReferenceRecord& record : collect(reader, expected)) {
      ++(record.kind() == wire::ReferenceKind::MARKET_RECORD ? markets : instruments);
    }
    return {markets, instruments};
  }

  void stop() const {
    process->send_signal(SIGTERM);
    EXPECT_EQ(process->wait_for_exit(std::chrono::seconds(20)), 0) << process->standard_error();
  }

  std::uint16_t health_port;
  std::unique_ptr<dse::test::Process> process;
  std::unique_ptr<dds::Participant> gateway;
};

TEST(DataServiceProcess, SeedsAnEmptyDatabasePublishesItAndAnswersAnEngine) {
  const Scratch scratch;
  const Running service(scratch);
  ASSERT_TRUE(service.ready()) << service.process->standard_error();
  EXPECT_TRUE(std::filesystem::exists(scratch.file("dse.db")));
  EXPECT_EQ(service.published(28), (std::pair<std::size_t, std::size_t>{3, 25}));

  // The engine of market 1 asks for the prices it starts from.
  const std::vector<std::string> partition{dds::shard_partition(0)};
  auto requests = service.gateway->writer(dds::kRpcRequests, partition.front()).value();
  auto replies = service.gateway->reader(dds::kRpcReplies, partition).value();
  ASSERT_TRUE(eventually([&] { return requests.matched() == 1 && replies.matched() == 1; }));
  const auto answer = ask_until_answered(requests, replies, Exchange::last_prices(1, "", 9));
  ASSERT_EQ(answer.status(), wire::RpcStatus::RPC_OK);
  ASSERT_EQ(answer.body().last_prices().prices().size(), 9U);
  EXPECT_STREQ(answer.body().last_prices().prices()[0].symbol().c_str(), "DRAXL");
  EXPECT_EQ(answer.body().last_prices().prices()[0].previous_close(), 8'725'000);

  service.stop();
  EXPECT_THAT(service.process->standard_output(), HasSubstr("3 markets, 25 instruments"));
  EXPECT_THAT(service.process->standard_output(), HasSubstr("published 28 reference records"));
  EXPECT_EQ(service.process->standard_error(), "");
}

TEST(DataServiceProcess, MakesAccountsTellsOfTheirChangesAndKeepsThem) {
  const Scratch scratch;
  const std::vector<std::string> partition{dds::shard_partition(0)};
  std::uint64_t account = 0;
  {
    const Running service(scratch);
    ASSERT_TRUE(service.ready()) << service.process->standard_error();
    auto requests = service.gateway->writer(dds::kRpcRequests, partition.front()).value();
    auto replies = service.gateway->reader(dds::kRpcReplies, partition).value();
    auto events = service.gateway->reader(dds::kAccountEvents, partition).value();
    ASSERT_TRUE(eventually([&] {
      return requests.matched() == 1 && replies.matched() == 1 && events.matched() == 1;
    }));

    const auto made = ask_until_answered(
        requests, replies, Exchange::account_change(wire::AccountAction::CREATE_GUEST, 11));
    ASSERT_EQ(made.status(), wire::RpcStatus::RPC_OK);
    account = made.body().account_change().account_id();

    ASSERT_EQ(ask_until_answered(requests, replies,
                                 Exchange::account_change(wire::AccountAction::RESET, 12, account))
                  .status(),
              wire::RpcStatus::RPC_OK);
    const auto told = collect(events, 1);
    ASSERT_EQ(told.size(), 1U);
    EXPECT_EQ(told[0].kind(), wire::AccountEventKind::ACCOUNT_RESET);
    EXPECT_EQ(told[0].account_id(), account);
    service.stop();
  }
  // The account is there after a restart, and the event is not told again.
  const Running again(scratch);
  ASSERT_TRUE(again.ready()) << again.process->standard_error();
  auto requests = again.gateway->writer(dds::kRpcRequests, partition.front()).value();
  auto replies = again.gateway->reader(dds::kRpcReplies, partition).value();
  auto events = again.gateway->reader(dds::kAccountEvents, partition).value();
  ASSERT_TRUE(eventually(
      [&] { return requests.matched() == 1 && replies.matched() == 1 && events.matched() == 1; }));
  const auto loaded = ask_until_answered(requests, replies, Exchange::account_load(account));
  ASSERT_EQ(loaded.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(loaded.body().account().cash(), kStartingBalance);
  EXPECT_THAT(collect(events, 1, std::chrono::milliseconds(500)), ::testing::IsEmpty());
  // The service works the leaderboard out by itself: nobody has traded, so it is empty.
  ASSERT_TRUE(eventually([&] {
    const wire::ServiceReply board = ask_until_answered(
        requests, replies, Exchange::leaderboard(wire::LeaderboardPeriod::PERIOD_ALL));
    return board.status() == wire::RpcStatus::RPC_OK &&
           board.body().leaderboard().computed_at() > 0;
  }));
  again.stop();
}

// § Messaging: the others watch the lease of a discovery server only, and learn that anyone else
// is gone from a server. The data service hosts the server; killed, both are gone at once.
TEST(DataServiceProcess, KilledWithTheDiscoveryServerItHostsItIsDroppedByThoseItLeavesBehind) {
  const Scratch scratch;
  const std::uint16_t port = dse::test::free_port();
  const std::string discovery = "127.0.0.1:" + std::to_string(port);
  // A domain of its own: a participant that is killed leaves ports behind that the next
  // participant on the host's domain is given, and with them what its peers still send
  // (ARCHITECTURE.md, outside programs). Other tests run beside this one.
  const std::map<std::string, std::string> settings{
      {"DSE_DISCOVERY_SERVER", discovery},
      {"DSE_DISCOVERY", discovery},
      {"DSE_DOMAIN_ID", std::to_string(dse::test::own_domain())}};
  const Running service(scratch, settings);
  ASSERT_TRUE(service.ready()) << service.process->standard_error();
  const std::vector<std::string> partition{dds::shard_partition(0)};
  auto requests = service.gateway->writer(dds::kRpcRequests, partition.front()).value();
  auto replies = service.gateway->reader(dds::kRpcReplies, partition).value();
  ASSERT_TRUE(eventually([&] { return requests.matched() == 1 && replies.matched() == 1; }));
  // The service is the server, and nobody else is there.
  EXPECT_EQ(service.gateway->discovery_servers(), 1U);
  EXPECT_EQ(service.gateway->peers(), 0U);

  service.process->send_signal(SIGKILL);
  EXPECT_NE(service.process->wait_for_exit(std::chrono::seconds(20)), 0);
  ASSERT_TRUE(eventually([&] { return requests.matched() == 0 && replies.matched() == 0; }))
      << "the gateway still writes to a data service that is gone";
  // The server is counted from what discovery says of participants, the matches from what
  // it says of their readers and writers: the one may be told a moment after the other.
  EXPECT_TRUE(eventually([&] { return service.gateway->discovery_servers() == 0; }));

  // The one that takes its place is the only one the gateway writes to, and it answers.
  std::map<std::string, std::string> again = settings;
  again.try_emplace("DSE_DATA_DIR", scratch.directory().string());
  again.try_emplace("DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed");
  again.try_emplace("DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(dse::test::free_port()));
  dse::test::Process next(DSE_DATA_SERVICE_BINARY, std::vector<std::string>{}, again);
  ASSERT_TRUE(eventually([&] { return requests.matched() == 1 && replies.matched() == 1; }));
  const auto answer = ask_until_answered(requests, replies, Exchange::last_prices(1, "", 9));
  EXPECT_EQ(answer.status(), wire::RpcStatus::RPC_OK);
  EXPECT_EQ(requests.matched(), 1);
  next.send_signal(SIGTERM);
  EXPECT_EQ(next.wait_for_exit(std::chrono::seconds(20)), 0) << next.standard_error();
}

TEST(DataServiceProcess, KeepsItsDatabaseAcrossRestartsUnlessToldToReset) {
  const Scratch scratch;
  {
    const Running first(scratch);
    ASSERT_TRUE(first.ready()) << first.process->standard_error();
    first.stop();
  }
  // What an operator added is still there after a restart: the seed is not loaded again.
  {
    Database database = std::move(*Database::open(scratch.file("dse.db")));
    ASSERT_TRUE(database.execute(
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES ('ADDED', 1, 'Added Example', 'Energy', 1, 100,"
        " 120000, 2000)"));
  }
  {
    const Running second(scratch);
    ASSERT_TRUE(second.ready()) << second.process->standard_error();
    EXPECT_EQ(second.published(29), (std::pair<std::size_t, std::size_t>{3, 26}));
    second.stop();
  }
  // DSE_SEED=reset starts over from the seed.
  {
    const Running third(scratch, {{"DSE_SEED", "reset"}});
    ASSERT_TRUE(third.ready()) << third.process->standard_error();
    EXPECT_EQ(third.published(28), (std::pair<std::size_t, std::size_t>{3, 25}));
    third.stop();
    EXPECT_THAT(third.process->standard_output(), HasSubstr("starting from an empty database"));
  }
}

TEST(DataServiceProcess, AnEmptyDatabaseWithoutAUsableSeedDoesNotStart) {
  const Scratch scratch;
  const Scratch seeds;
  std::ofstream(seeds.directory() / "bad.toml") << "[[market]]\nid = 1\nname = \"main\"\n"
                                                   "[[instrument]]\nsymbol = \"abc\"\n";
  const Running service(scratch, {{"DSE_SEED_DIR", seeds.directory().string()}});
  EXPECT_EQ(service.process->wait_for_exit(std::chrono::seconds(20)), 1);
  const std::string errors = service.process->standard_error();
  EXPECT_THAT(errors, HasSubstr("dse-data-service: the database has no reference data and the "
                                "seed cannot be used:"));
  EXPECT_THAT(errors, HasSubstr("bad.toml: instrument abc: a symbol is capital letters"));
  EXPECT_THAT(errors, HasSubstr("bad.toml: instrument abc: market must be"));

  const Scratch other;
  const Running missing(other, {{"DSE_SEED_DIR", "/nonexistent/seed"}});
  EXPECT_EQ(missing.process->wait_for_exit(std::chrono::seconds(20)), 1);
  EXPECT_THAT(missing.process->standard_error(), HasSubstr("cannot read the seed directory"));
}

// What cannot be written is not to be passed over: it ends, as the engine does when its journal
// fails, and started again goes on from what is there.
TEST(DataServiceProcess, ADatabaseThatCannotBeWrittenEndsItAndItStartsAgainWhenItCan) {
  const Scratch scratch;
  {
    const Running service(scratch);
    ASSERT_TRUE(service.ready()) << service.process->standard_error();
    auto other = Database::open(scratch.file("dse.db"));
    ASSERT_TRUE(other.has_value()) << other.error();
    // Someone else's lock, which it waits five seconds for: to it as good as a full disk.
    ASSERT_TRUE(other->execute("BEGIN IMMEDIATE"));
    EXPECT_EQ(service.process->wait_for_exit(std::chrono::seconds(40)), 1);
    EXPECT_THAT(service.process->standard_error(),
                HasSubstr("the database cannot be written: database is locked"));
  }
  const Running again(scratch);
  EXPECT_TRUE(again.ready()) << again.process->standard_error();
  again.stop();
}

TEST(DataServiceProcess, ADataDirectoryItCannotUseIsARunTimeFailure) {
  const Scratch scratch;
  std::ofstream(scratch.directory() / "file") << "not a directory";
  const Running service(scratch, {{"DSE_DATA_DIR", (scratch.directory() / "file" / "x").string()}});
  EXPECT_EQ(service.process->wait_for_exit(std::chrono::seconds(20)), 1);
  EXPECT_THAT(service.process->standard_error(), HasSubstr("cannot create the data directory"));
}

// § Data service, "Copies". A process that takes the place of a killed one on the same machine can
// be connected to everyone and hear nobody (§ Messaging).
TEST(DataServiceProcess, ACopyThatIsConnectedToAnotherAndHearsNothingOfItJoinsAnew) {
  const Scratch scratch;
  const DdsLoopback loopback;
  const std::string own = std::format("127.0.0.1:{}", dse::test::free_udp_port());
  const std::uint16_t health = dse::test::free_port();
  dse::test::Process service(
      DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
      {{"DSE_DATA_DIR", scratch.directory().string()},
       {"DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed"},
       {"DSE_DOMAIN_ID", std::to_string(loopback.options("x").domain_id)},
       {"DSE_DISCOVERY", std::format("127.0.0.1:{},{}", loopback.server_address().port, own)},
       {"DSE_DISCOVERY_SERVER", own},
       {"DSE_HEALTH_ADDR", std::format("127.0.0.1:{}", health)}});
  // The other copy: it is there and says nothing.
  const auto silent = loopback.join("silent");
  const auto says = silent->writer(dds::kCopies, dds::shard_partition(0)).value();
  ASSERT_TRUE(eventually([&] { return says.matched() == 1; })) << service.standard_output();
  const auto metrics = [&] {
    const auto got =
        http_get({.host = "127.0.0.1", .port = health}, "/metrics", std::chrono::seconds(2));
    return got ? got->body : std::string{};
  };
  EXPECT_TRUE(eventually([&] { return metrics().contains("\ndse_data_rejoined_total 1\n"); },
                         std::chrono::seconds(30)))
      << service.standard_output();
  // Once is enough: the other may be what is wrong. It does not wait for it for ever either.
  EXPECT_TRUE(eventually([&] { return metrics().contains("\ndse_data_leads 1\n"); },
                         std::chrono::seconds(40)))
      << service.standard_output();
  EXPECT_THAT(metrics(), HasSubstr("\ndse_data_rejoined_total 1\n"));
  service.send_signal(SIGTERM);
  EXPECT_EQ(service.wait_for_exit(std::chrono::seconds(20)), 0) << service.standard_error();
}

}  // namespace
}  // namespace dse::data
