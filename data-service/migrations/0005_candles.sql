-- Candles and day statistics (spec 06): built from the prints as they are
-- recorded, each print counted once.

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
