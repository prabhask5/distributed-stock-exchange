-- What the simulated traders do, and how people do against them (§ Data service, "The firms"):
-- counted from the executions, which are not kept as long. A row names the trading day it is of;
-- only the day that goes on and the last one with a trade before it are kept.

-- How far each market's executions have been counted.
CREATE TABLE firms_counted (
  market_id INTEGER PRIMARY KEY,
  report_seq INTEGER NOT NULL
) STRICT;

-- The exchange's trades of a day, and those with a person on a side.
CREATE TABLE firm_market (
  day INTEGER PRIMARY KEY,
  trades INTEGER NOT NULL,
  with_people INTEGER NOT NULL
) STRICT;

-- A simulated trader's trades in a symbol: how many, the shares both ways, those bought less
-- those sold, and what they brought in less what they cost.
CREATE TABLE firm_shares (
  day INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  trades INTEGER NOT NULL,
  shares INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  cash INTEGER NOT NULL,
  PRIMARY KEY (day, account_id, symbol)
) STRICT, WITHOUT ROWID;

-- Its largest orders by what of them traded.
CREATE TABLE firm_largest (
  day INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  order_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  side INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  notional INTEGER NOT NULL,
  PRIMARY KEY (day, account_id, order_id)
) STRICT, WITHOUT ROWID;

-- Its trades by the minute, counted from the Unix epoch: the last half hour.
CREATE TABLE firm_minutes (
  account_id INTEGER NOT NULL,
  minute INTEGER NOT NULL,
  trades INTEGER NOT NULL,
  PRIMARY KEY (account_id, minute)
) STRICT, WITHOUT ROWID;

-- A person's trades with a simulated trader in a symbol, from the person's side.
CREATE TABLE firm_results (
  day INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  firm_id INTEGER NOT NULL,
  symbol TEXT NOT NULL,
  trades INTEGER NOT NULL,
  quantity INTEGER NOT NULL,
  cash INTEGER NOT NULL,
  PRIMARY KEY (day, account_id, firm_id, symbol)
) STRICT, WITHOUT ROWID;
CREATE INDEX firm_results_by_account ON firm_results (account_id);
