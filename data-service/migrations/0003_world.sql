-- The world around the companies (§ News), and a trading day as long as a real one.

-- A compressed day is eight hours of the clock: six and a half of session, in real time. Markets
-- with a day of their own keep it. An engine takes a changed market up when it starts (§ Matching
-- engine, "When a market changes").
UPDATE markets SET closed_seconds = 3600, pre_open_seconds = 1800, continuous_seconds = 22800,
  revision = revision + 1
  WHERE schedule_kind = 'compressed' AND closed_seconds = 1200 AND pre_open_seconds = 600
    AND continuous_seconds = 12000 AND closing_call_seconds = 600;

-- What is to be known of a company beside its listing.
CREATE TABLE companies (
  symbol TEXT PRIMARY KEY REFERENCES instruments (symbol) ON DELETE CASCADE,
  -- Shares there are of it.
  shares INTEGER NOT NULL CHECK (shares > 0),
  -- Its price when it came into the index, which was 1,000 when the first ones did.
  base INTEGER NOT NULL CHECK (base > 0),
  -- 1 for the fund that holds all the others.
  fund INTEGER NOT NULL DEFAULT 0 CHECK (fund IN (0, 1))
) STRICT, WITHOUT ROWID;

-- Every headline that was let out, by the id its asker chose. `effects` is `SYMBOL:hundredths of a
-- percent` for each company it is about, with a space between.
CREATE TABLE headlines (
  id INTEGER PRIMARY KEY,
  at INTEGER NOT NULL,
  kind INTEGER NOT NULL,
  title TEXT NOT NULL,
  detail TEXT NOT NULL,
  effects TEXT NOT NULL,
  mood_bp INTEGER NOT NULL,
  trader TEXT NOT NULL,
  forced INTEGER NOT NULL,
  takeover INTEGER NOT NULL,
  by_owner INTEGER NOT NULL
) STRICT;
CREATE INDEX headlines_by_time ON headlines (at);

-- The most there has ever been of something (§ News, records).
CREATE TABLE records (
  record INTEGER PRIMARY KEY,
  value INTEGER NOT NULL,
  at INTEGER NOT NULL,
  before INTEGER NOT NULL DEFAULT 0,
  trader TEXT NOT NULL DEFAULT '',
  symbol TEXT NOT NULL DEFAULT ''
) STRICT;

-- When the whole market was paused on a trading day because the index fell (§ Market rules).
CREATE TABLE whole_pauses (
  trading_day INTEGER NOT NULL,
  level INTEGER NOT NULL CHECK (level BETWEEN 1 AND 3),
  at INTEGER NOT NULL,
  until INTEGER NOT NULL,
  fell_bp INTEGER NOT NULL,
  resumed INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (trading_day, level)
) STRICT, WITHOUT ROWID;

-- A trading day has another number now: what was counted by the old numbers is let go of, which is
-- a day of the simulated traders' figures.
DELETE FROM firm_market;
DELETE FROM firm_shares;
DELETE FROM firm_largest;
DELETE FROM firm_results;

-- What an account was worth when a trading day began, and what it had made by then in all (§ Data
-- service, "Over time"): a row for each day, kept as long as the days themselves.
CREATE TABLE fortunes (
  account_id INTEGER NOT NULL,
  day INTEGER NOT NULL,
  at INTEGER NOT NULL,
  equity INTEGER NOT NULL,
  made INTEGER NOT NULL,
  PRIMARY KEY (account_id, day)
) STRICT, WITHOUT ROWID;
CREATE INDEX fortunes_by_time ON fortunes (at);

-- What a simulated trader had made before it last began anew, and when that was: that it went
-- broke stays part of what it made in all.
CREATE TABLE made_before (
  account_id INTEGER PRIMARY KEY,
  made INTEGER NOT NULL,
  at INTEGER NOT NULL,
  times INTEGER NOT NULL
) STRICT;

-- When each trading day began, and the index then, in hundredths of a point.
CREATE TABLE exchange_days (
  day INTEGER PRIMARY KEY,
  at INTEGER NOT NULL,
  index_value INTEGER NOT NULL
) STRICT;

-- The board has a place for the week (2) and the month (3) as well.
DROP TABLE leaderboard;
CREATE TABLE leaderboard (
  period INTEGER NOT NULL CHECK (period BETWEEN 0 AND 3),
  rank INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  display_name TEXT NOT NULL,
  kind TEXT NOT NULL,
  equity INTEGER NOT NULL,
  return_bp INTEGER NOT NULL,
  PRIMARY KEY (period, rank)
) STRICT, WITHOUT ROWID;
CREATE INDEX leaderboard_by_account ON leaderboard (period, account_id);
