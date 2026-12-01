-- Reference data (spec 06): the markets, their schedules and their instruments.
-- Prices are integers in 1/10,000 of a dollar, as everywhere in the exchange.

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
  -- Limit Up-Limit Down tier (spec 05).
  tier INTEGER NOT NULL CHECK (tier IN (1, 2)),
  round_lot INTEGER NOT NULL CHECK (round_lot > 0),
  reference_price INTEGER NOT NULL CHECK (reference_price > 0),
  -- Yearly volatility of the simulator's fair value, in hundredths of a percent (spec 10).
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
