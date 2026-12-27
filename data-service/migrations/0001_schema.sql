-- What the data service keeps (§ Data service). Money and prices are integers in 1/10,000
-- of a dollar; times are Unix nanoseconds unless a column says otherwise; sides, types,
-- statuses and reasons are the numbers of idl/common.idl and idl/exec.idl, which never
-- change meaning.

-- Reference data: the markets, their schedules and their instruments ----------------------------

CREATE TABLE markets (
  market_id INTEGER PRIMARY KEY CHECK (market_id BETWEEN 1 AND 65535),
  name TEXT NOT NULL UNIQUE,
  schedule_kind TEXT NOT NULL CHECK (schedule_kind IN ('compressed', 'real')),
  closed_seconds INTEGER NOT NULL CHECK (closed_seconds > 0),
  pre_open_seconds INTEGER NOT NULL CHECK (pre_open_seconds > 0),
  continuous_seconds INTEGER NOT NULL CHECK (continuous_seconds > 0),
  closing_call_seconds INTEGER NOT NULL CHECK (closing_call_seconds > 0),
  closing_cutoff_seconds INTEGER NOT NULL CHECK (closing_cutoff_seconds >= 0),
  max_gtc_days INTEGER NOT NULL CHECK (max_gtc_days > 0),
  revision INTEGER NOT NULL DEFAULT 1
) STRICT;

-- Days without trading under a real schedule, as yyyymmdd.
CREATE TABLE holidays (
  market_id INTEGER NOT NULL REFERENCES markets (market_id) ON DELETE CASCADE,
  day INTEGER NOT NULL CHECK (day BETWEEN 19700101 AND 99991231),
  PRIMARY KEY (market_id, day)
) STRICT, WITHOUT ROWID;

CREATE TABLE instruments (
  symbol TEXT PRIMARY KEY CHECK (length(symbol) BETWEEN 1 AND 8),
  market_id INTEGER NOT NULL REFERENCES markets (market_id),
  display_name TEXT NOT NULL,
  sector TEXT NOT NULL,
  -- Limit Up-Limit Down tier (§ Market rules).
  tier INTEGER NOT NULL CHECK (tier IN (1, 2)),
  round_lot INTEGER NOT NULL CHECK (round_lot > 0),
  reference_price INTEGER NOT NULL CHECK (reference_price > 0),
  -- Yearly volatility of the simulator's fair value, in hundredths of a percent (§ Simulator).
  volatility INTEGER NOT NULL CHECK (volatility >= 0),
  revision INTEGER NOT NULL DEFAULT 1
) STRICT, WITHOUT ROWID;

CREATE INDEX instruments_by_market ON instruments (market_id, symbol);

-- Prices at or above from_price move in steps of tick; an instrument with no
-- rows has the exchange's tick table.
CREATE TABLE tick_rules (
  symbol TEXT NOT NULL REFERENCES instruments (symbol) ON DELETE CASCADE,
  from_price INTEGER NOT NULL CHECK (from_price >= 0),
  tick INTEGER NOT NULL CHECK (tick > 0),
  PRIMARY KEY (symbol, from_price)
) STRICT, WITHOUT ROWID;

-- Accounts --------------------------------------------------------------------------------------

CREATE TABLE accounts (
  account_id INTEGER PRIMARY KEY CHECK (account_id > 0),
  kind TEXT NOT NULL CHECK (kind IN ('guest', 'github', 'bot')),
  display_name TEXT NOT NULL,
  github_id INTEGER UNIQUE,
  github_login TEXT,
  -- The account's self-trade prevention when an order does not say (§ Market rules).
  self_trade_prevention INTEGER NOT NULL DEFAULT 1 CHECK (self_trade_prevention BETWEEN 1 AND 4),
  starting_balance INTEGER NOT NULL CHECK (starting_balance >= 0),
  created_at INTEGER NOT NULL,
  last_seen_at INTEGER NOT NULL,
  -- A guest that was merged into a GitHub account: what it had and what its
  -- orders still trade belong to that account. Balances and positions are kept
  -- for the account that owns, never for one that was merged.
  merged_into INTEGER REFERENCES accounts (account_id),
  -- A guest that was given up at sign-in.
  closed_at INTEGER,
  -- Counts the account's events (`AccountEvent.event_seq`).
  event_seq INTEGER NOT NULL DEFAULT 0
) STRICT;
-- Read with every page of an account's history, and when an idle guest is let go of.
CREATE INDEX accounts_merged ON accounts (merged_into) WHERE merged_into IS NOT NULL;

-- Cash and shares given or taken other than by a trade: a reset takes an
-- account back to its starting balance with these, so that balances and
-- positions stay what the starting balances, the executions and the
-- adjustments give, and `rebuild` can make them again.
CREATE TABLE adjustments (
  adjustment_id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL,
  time INTEGER NOT NULL,
  reason TEXT NOT NULL CHECK (reason IN ('reset', 'merge', 'credit')),
  cash INTEGER NOT NULL DEFAULT 0,
  -- Shares of `symbol`; NULL and 0 for an adjustment of cash alone.
  symbol TEXT,
  quantity INTEGER NOT NULL DEFAULT 0,
  CHECK ((symbol IS NULL) = (quantity = 0))
) STRICT;
CREATE INDEX adjustments_by_account ON adjustments (account_id);

-- The changes that were asked for, by the key the asker chose, and how each ended:
-- the same key again is answered with what the change gave and is not made twice. A
-- change that was refused is remembered like one that was made, so that the same
-- request arriving again later is refused again and not carried out because things
-- have changed meanwhile. Credential changes that were refused are kept here too,
-- with actions from 100.
CREATE TABLE account_requests (
  request_key INTEGER PRIMARY KEY,
  action INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  existed INTEGER NOT NULL DEFAULT 0,
  time INTEGER NOT NULL,
  -- 0 done, 1 not found, 2 invalid.
  status INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE INDEX account_requests_by_account ON account_requests (account_id);

-- What gateways are told of an account, in the order it happened. A row is
-- written with the change it tells of and marked once it has been published,
-- so that a crash between the two publishes it at the next start.
CREATE TABLE account_events (
  account_id INTEGER NOT NULL,
  event_seq INTEGER NOT NULL,
  kind INTEGER NOT NULL,
  other_account_id INTEGER NOT NULL DEFAULT 0,
  amount INTEGER NOT NULL DEFAULT 0,
  published INTEGER NOT NULL DEFAULT 0,
  -- The gateway the event is for; 0 for every gateway that holds the account.
  gateway_id INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (account_id, event_seq)
) STRICT, WITHOUT ROWID;
CREATE INDEX account_events_unpublished ON account_events (published) WHERE published = 0;

-- Leases and credentials ------------------------------------------------------------------------

-- Which gateway holds each active account, and until when (Unix nanoseconds).
-- `wanted_by` is the gateway that asked for the account while it was held:
-- the holder has been told to let go (kick) once for it.
CREATE TABLE leases (
  account_id INTEGER PRIMARY KEY,
  gateway_id INTEGER NOT NULL,
  expires_at INTEGER NOT NULL,
  wanted_by INTEGER NOT NULL DEFAULT 0
) STRICT;

-- FIX credentials and API tokens. No secret is kept: a FIX password as its
-- argon2id hash, a token as the SHA-256 of the whole token.
CREATE TABLE credentials (
  credential_id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts (account_id),
  kind TEXT NOT NULL CHECK (kind IN ('fix', 'token')),
  -- A FIX credential's SenderCompID; of a token, its first characters, for display.
  identity TEXT NOT NULL,
  secret_hash TEXT NOT NULL,
  label TEXT NOT NULL DEFAULT '',
  -- 0 read, 1 trade.
  scope INTEGER NOT NULL DEFAULT 1 CHECK (scope IN (0, 1)),
  cancel_on_disconnect INTEGER NOT NULL DEFAULT 0,
  request_key INTEGER NOT NULL UNIQUE,
  created_at INTEGER NOT NULL,
  last_used_at INTEGER NOT NULL DEFAULT 0,
  revoked_at INTEGER
) STRICT;
CREATE INDEX credentials_by_account ON credentials (account_id, credential_id);
CREATE UNIQUE INDEX credentials_fix_identity ON credentials (identity) WHERE kind = 'fix';
CREATE UNIQUE INDEX credentials_token_hash ON credentials (secret_hash) WHERE kind = 'token';

-- The engines' output ---------------------------------------------------------------------------

-- How far each market's streams have been applied: its execution reports by
-- report_seq (all gateways' together) and its market data by stream_seq.
-- What makes applying them idempotent, and where to ask the engine to go on
-- from after a restart.
CREATE TABLE applied (
  market_id INTEGER PRIMARY KEY,
  report_seq INTEGER NOT NULL DEFAULT 0,
  md_stream_seq INTEGER NOT NULL DEFAULT 0
) STRICT;

-- Every execution report, as it was published.
CREATE TABLE executions (
  market_id INTEGER NOT NULL,
  report_seq INTEGER NOT NULL,
  market_seq INTEGER NOT NULL,
  stream_seq INTEGER NOT NULL,
  time INTEGER NOT NULL,
  gateway_id INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  client_order_id INTEGER NOT NULL,
  original_client_order_id INTEGER NOT NULL,
  order_id INTEGER NOT NULL,
  exec_id INTEGER NOT NULL,
  exec_type INTEGER NOT NULL,
  order_status INTEGER NOT NULL,
  reject_reason INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  side INTEGER NOT NULL,
  type INTEGER NOT NULL,
  time_in_force INTEGER NOT NULL,
  price INTEGER NOT NULL,
  stop_price INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  last_price INTEGER NOT NULL,
  last_quantity INTEGER NOT NULL,
  cumulative_quantity INTEGER NOT NULL,
  leaves_quantity INTEGER NOT NULL,
  cumulative_notional INTEGER NOT NULL,
  trade_id INTEGER NOT NULL,
  aggressor INTEGER NOT NULL,
  trade_condition INTEGER NOT NULL,
  affected_orders INTEGER NOT NULL,
  PRIMARY KEY (market_id, report_seq)
) STRICT, WITHOUT ROWID;

CREATE INDEX executions_by_account ON executions (account_id, time);
CREATE INDEX executions_by_order ON executions (order_id, report_seq) WHERE order_id != 0;

-- Every order's latest state.
CREATE TABLE orders (
  order_id INTEGER PRIMARY KEY,
  market_id INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  gateway_id INTEGER NOT NULL,
  client_order_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  side INTEGER NOT NULL,
  type INTEGER NOT NULL,
  time_in_force INTEGER NOT NULL,
  price INTEGER NOT NULL,
  stop_price INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  cumulative_quantity INTEGER NOT NULL,
  leaves_quantity INTEGER NOT NULL,
  cumulative_notional INTEGER NOT NULL,
  status INTEGER NOT NULL,
  created_time INTEGER NOT NULL,
  updated_time INTEGER NOT NULL,
  -- The report_seq of the report that left it like this.
  updated_seq INTEGER NOT NULL
) STRICT;

-- Open orders (statuses 0 and 1) by account: what a gateway loads at logon.
CREATE INDEX orders_open_by_account ON orders (account_id, order_id) WHERE status IN (0, 1);
CREATE INDEX orders_by_account ON orders (account_id, order_id);

-- Every print.
CREATE TABLE trades (
  market_id INTEGER NOT NULL,
  trade_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  time INTEGER NOT NULL,
  price INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  aggressor INTEGER NOT NULL,
  condition INTEGER NOT NULL,
  PRIMARY KEY (market_id, trade_id)
) STRICT, WITHOUT ROWID;

CREATE INDEX trades_by_symbol ON trades (symbol, time);

-- What an engine that starts without a journal starts from.
CREATE TABLE last_prices (
  symbol TEXT PRIMARY KEY,
  last INTEGER NOT NULL,
  previous_close INTEGER NOT NULL,
  updated_time INTEGER NOT NULL
) STRICT, WITHOUT ROWID;

-- Balances and positions ------------------------------------------------------------------------

-- Derived: what the starting balances, the executions, the adjustments and what was
-- let go of give. `rebuild` makes them again.
CREATE TABLE balances (
  account_id INTEGER PRIMARY KEY,
  cash INTEGER NOT NULL
) STRICT;

CREATE TABLE positions (
  account_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  quantity INTEGER NOT NULL CHECK (quantity != 0),
  -- What the shares cost: the sum of what was paid for those still held, in
  -- price units. A purchase adds its price for each share; a sale takes away
  -- the same part of the cost as of the shares; shares given other than by a
  -- trade cost nothing.
  cost INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (account_id, symbol)
) STRICT, WITHOUT ROWID;

-- What the executions that are no longer kept came to, by account: a simulated trader's
-- are kept for some hours, a person's up to a number of them (§ Data service, retention).
CREATE TABLE let_go_cash (
  account_id INTEGER PRIMARY KEY,
  cash INTEGER NOT NULL
) STRICT;

CREATE TABLE let_go_shares (
  account_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  quantity INTEGER NOT NULL,
  PRIMARY KEY (account_id, symbol)
) STRICT, WITHOUT ROWID;

-- Candles and day statistics: built from the prints as they are recorded ------------------------

-- Open, high, low, close, volume and notional of a symbol's prints in
-- [start_time, start_time + interval): intervals of 1, 60, 300 and 3600
-- seconds, counted from the Unix epoch. Times are Unix nanoseconds.
CREATE TABLE candles (
  symbol TEXT NOT NULL,
  interval_seconds INTEGER NOT NULL CHECK (interval_seconds IN (1, 60, 300, 3600)),
  start_time INTEGER NOT NULL,
  open INTEGER NOT NULL,
  high INTEGER NOT NULL,
  low INTEGER NOT NULL,
  close INTEGER NOT NULL,
  volume INTEGER NOT NULL,
  notional INTEGER NOT NULL,
  PRIMARY KEY (symbol, interval_seconds, start_time)
) STRICT, WITHOUT ROWID;

-- The same of a symbol's prints in one trading day of its market. The day is
-- the one the market's schedule puts the print in (the engine's reckoning);
-- start_time is when that day's cycle begins under a compressed schedule and
-- 00:00 UTC of its date under a real one.
CREATE TABLE day_stats (
  symbol TEXT NOT NULL,
  trading_day INTEGER NOT NULL,
  start_time INTEGER NOT NULL,
  open INTEGER NOT NULL,
  high INTEGER NOT NULL,
  low INTEGER NOT NULL,
  close INTEGER NOT NULL,
  volume INTEGER NOT NULL,
  notional INTEGER NOT NULL,
  PRIMARY KEY (symbol, trading_day)
) STRICT, WITHOUT ROWID;

-- The leaderboard: human accounts by return, worked out every 10 s ------------------------------

-- An account's equity at the first working-out of a trading day in which it
-- was there: what its return over the day is measured against. A reset or a
-- merge removes the account's mark, so that its day starts over.
CREATE TABLE equity_marks (
  account_id INTEGER PRIMARY KEY,
  day INTEGER NOT NULL,
  equity INTEGER NOT NULL
) STRICT;

-- The board as last worked out: period 0 is the day, 1 all time.
CREATE TABLE leaderboard (
  period INTEGER NOT NULL CHECK (period IN (0, 1)),
  rank INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  display_name TEXT NOT NULL,
  kind TEXT NOT NULL,
  equity INTEGER NOT NULL,
  return_bp INTEGER NOT NULL,
  PRIMARY KEY (period, rank)
) STRICT, WITHOUT ROWID;
-- Not unique, which it is all the same: a copy makes a change of the whole board row by
-- row, and an account passes through two places.
CREATE INDEX leaderboard_by_account ON leaderboard (period, account_id);

-- When it was worked out, for which trading day, and how many accounts are on it.
CREATE TABLE leaderboard_run (
  only_row INTEGER PRIMARY KEY CHECK (only_row = 1),
  computed_at INTEGER NOT NULL,
  day INTEGER NOT NULL,
  accounts INTEGER NOT NULL
) STRICT;

-- How far a database is, for its copies ---------------------------------------------------------

-- How many commits it has had that were passed on, and who led when. Every database
-- starts with none.
CREATE TABLE copied (
  only_row INTEGER PRIMARY KEY CHECK (only_row = 1),
  seq INTEGER NOT NULL
) STRICT;
INSERT INTO copied (only_row, seq) VALUES (1, 0);

CREATE TABLE terms (
  term INTEGER PRIMARY KEY,
  leader INTEGER NOT NULL,
  -- The first commit of the term.
  began INTEGER NOT NULL,
  at INTEGER NOT NULL
) STRICT;
