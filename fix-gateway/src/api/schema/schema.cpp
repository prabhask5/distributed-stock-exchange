#include <glaze/json/schema.hpp>

#include <string>

#include "dse/gateway/api/firms.hpp"
#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/api/web.hpp"
#include "dse/gateway/api/world.hpp"

// By itself, in a directory of its own, because of what clang's analyzer says of glaze's
// schema.hpp when it is instantiated for a tagged variant (see the .clang-tidy beside this).

namespace dse::gateway::api {

std::string schema() {
  std::string document = R"({"client":)";
  document += glz::write_json_schema<ClientMessage>().value_or("{}");
  document += R"(,"server":)";
  document += glz::write_json_schema<ServerMessage>().value_or("{}");
  // The bodies of the HTTP endpoints, by the name the generated types have for them.
  document += R"(,"http":{"Markets":)";
  document += glz::write_json_schema<Markets>().value_or("{}");
  document += R"(,"Instruments":)";
  document += glz::write_json_schema<Instruments>().value_or("{}");
  document += R"(,"AccountView":)";
  document += glz::write_json_schema<AccountView>().value_or("{}");
  document += R"(,"Candles":)";
  document += glz::write_json_schema<Candles>().value_or("{}");
  document += R"(,"Trades":)";
  document += glz::write_json_schema<Trades>().value_or("{}");
  document += R"(,"Leaderboard":)";
  document += glz::write_json_schema<Leaderboard>().value_or("{}");
  document += R"(,"Firms":)";
  document += glz::write_json_schema<Firms>().value_or("{}");
  document += R"(,"FirmResults":)";
  document += glz::write_json_schema<FirmResults>().value_or("{}");
  document += R"(,"Orders":)";
  document += glz::write_json_schema<Orders>().value_or("{}");
  document += R"(,"Executions":)";
  document += glz::write_json_schema<Executions>().value_or("{}");
  document += R"(,"Credentials":)";
  document += glz::write_json_schema<Credentials>().value_or("{}");
  document += R"(,"NewCredential":)";
  document += glz::write_json_schema<NewCredential>().value_or("{}");
  document += R"(,"Topology":)";
  document += glz::write_json_schema<Topology>().value_or("{}");
  document += R"(,"SiteConfig":)";
  document += glz::write_json_schema<SiteConfig>().value_or("{}");
  document += R"(,"Traders":)";
  document += glz::write_json_schema<Traders>().value_or("{}");
  document += R"(,"TraderPage":)";
  document += glz::write_json_schema<TraderPage>().value_or("{}");
  document += R"(,"News":)";
  document += glz::write_json_schema<News>().value_or("{}");
  document += R"(,"Movers":)";
  document += glz::write_json_schema<Movers>().value_or("{}");
  document += R"(,"Companies":)";
  document += glz::write_json_schema<Companies>().value_or("{}");
  document += R"(,"Races":)";
  document += glz::write_json_schema<Races>().value_or("{}");
  document += R"(,"Speed":)";
  document += glz::write_json_schema<Speed>().value_or("{}");
  document += R"(,"ExchangeHistory":)";
  document += glz::write_json_schema<ExchangeHistory>().value_or("{}");
  document += R"(,"AccountHistory":)";
  document += glz::write_json_schema<AccountHistory>().value_or("{}");
  document += R"(,"Stories":)";
  document += glz::write_json_schema<Stories>().value_or("{}");
  // What the endpoints that change something are sent.
  document += R"(},"requests":{"GuestRequest":)";
  document += glz::write_json_schema<GuestRequest>().value_or("{}");
  document += R"(,"MergeRequest":)";
  document += glz::write_json_schema<MergeRequest>().value_or("{}");
  document += R"(,"AccountSettings":)";
  document += glz::write_json_schema<AccountSettings>().value_or("{}");
  document += R"(,"CredentialRequest":)";
  document += glz::write_json_schema<CredentialRequest>().value_or("{}");
  document += R"(,"HeadlineRequest":)";
  document += glz::write_json_schema<HeadlineRequest>().value_or("{}");
  document += "}}";
  return document;
}

}  // namespace dse::gateway::api
