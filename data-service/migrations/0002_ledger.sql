-- Accounts and everything derived from the engines' output (spec 06). Money
-- and prices are integers in 1/10,000 of a dollar; times are Unix nanoseconds;
-- sides, types, statuses and reasons are the numbers of idl/common.idl and
-- idl/exec.idl, which never change meaning.

CREATE TABLE accounts (
  account_id INTEGER PRIMARY KEY CHECK (account_id > 0),
  kind TEXT NOT NULL CHECK (kind IN ('guest', 'github', 'bot')),
  display_name TEXT NOT NULL,
  github_id INTEGER UNIQUE,
  github_login TEXT,
  -- The account's self-trade prevention when an order does not say (spec 05).
  self_trade_prevention INTEGER NOT NULL DEFAULT 1 CHECK (self_trade_prevention BETWEEN 1 AND 4),
  starting_balance INTEGER NOT NULL CHECK (starting_balance >= 0),
  created_at INTEGER NOT NULL,
  last_seen_at INTEGER NOT NULL
) STRICT;

-- Derived: an account's starting balance and its trades. `rebuild` makes them again.
CREATE TABLE balances (
  account_id INTEGER PRIMARY KEY,
  cash INTEGER NOT NULL
) STRICT;

CREATE TABLE positions (
  account_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  quantity INTEGER NOT NULL CHECK (quantity != 0),
  PRIMARY KEY (account_id, symbol)
) STRICT, WITHOUT ROWID;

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
