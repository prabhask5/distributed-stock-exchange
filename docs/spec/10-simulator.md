# 10 — Simulator

Bots give every symbol a live, two-sided market so the exchange never looks empty, without any outside data. They run inside a gateway (`DSE_SIM=on`, on exactly one gateway per deployment) as in-process sessions on the internal session API (spec 07), with bot accounts (`kind = bot`, large balances, excluded from the leaderboard and marked "bot" wherever an account name shows).

## Price model

Each symbol has a hidden **fair value** following geometric Brownian motion with per-symbol volatility from the seed data, plus rare jumps ("news": Poisson, about one per symbol per trading day, ±2–8 %), a sector factor shared by symbols of the same sector, and mean reversion toward the last close across the closed phase so days connect. The fair value never appears in any API. Randomness is seeded (`DSE_SIM_SEED`) so a run is reproducible in tests.

## Agents

- **Market makers** (2–3 per symbol): quote a ladder of 3–5 levels each side around fair value with a spread that widens with volatility and inventory; skew quotes against inventory; replace quotes as fair value moves (using cancel/replace, so priority rules apply to them); pull quotes during limit states and halts; participate in auctions with at-the-open/at-the-close orders.
- **Noise traders:** Poisson arrivals of small marketable and passive orders, both sides, with sizes from a heavy-tailed distribution; occasionally use stop orders.
- **Momentum traders:** react to recent returns with marketable orders, so news moves propagate and bands and limit states actually happen sometimes.

Humans can trade against all of them; market makers do not use any information a human cannot see except the fair value.

## Load

Defaults are sized for a small server: about 20 order messages per second per symbol on average, configurable with `DSE_SIM_RATE`. The simulator's CPU use counts toward the gateway's budget (spec 11). Bots respect the same rate limits as FIX sessions, with a higher bot tier.

## Acceptance criteria

- [ ] With only bots running, every symbol has a two-sided book within 10 s of the open and during at least 99 % of continuous trading (measured over a simulated week of compressed days in the soak test).
- [ ] Spreads and daily volatility stay within configured ranges; at least one limit state per simulated week across all symbols with default settings.
- [ ] Same seed and same inputs give identical bot orders (determinism test).
- [ ] Bots never appear on the leaderboard and are labelled in every API response that names an account.
