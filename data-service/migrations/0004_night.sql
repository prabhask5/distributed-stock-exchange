-- The night between two trading days (§ Data service, "The night"): what is paid and what changes
-- while the market is closed; and orders that do not show.

-- Cash and shares are given and taken for more reasons. SQLite changes no check, so the table is
-- made again.
CREATE TABLE adjustments_new (
  adjustment_id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL,
  time INTEGER NOT NULL,
  -- `capital`: what a simulated firm has to work with was changed. The others are what holding,
  -- borrowing and trading came to.
  reason TEXT NOT NULL CHECK (reason IN ('reset', 'merge', 'credit', 'capital', 'fees', 'interest',
    'dividend', 'split', 'delisted')),
  cash INTEGER NOT NULL DEFAULT 0,
  -- Shares of `symbol`; NULL and 0 for an adjustment of cash alone.
  symbol TEXT,
  quantity INTEGER NOT NULL DEFAULT 0,
  CHECK ((symbol IS NULL) = (quantity = 0))
) STRICT;
INSERT INTO adjustments_new SELECT adjustment_id, account_id, time, reason, cash, symbol, quantity
  FROM adjustments;
DROP TABLE adjustments;
ALTER TABLE adjustments_new RENAME TO adjustments;
CREATE INDEX adjustments_by_account ON adjustments (account_id);

-- What the exchange takes for a trade, less than nothing for a reward; and how an order shows.
ALTER TABLE executions ADD COLUMN fee INTEGER NOT NULL DEFAULT 0;
ALTER TABLE executions ADD COLUMN display INTEGER NOT NULL DEFAULT 0;
ALTER TABLE executions ADD COLUMN display_quantity INTEGER NOT NULL DEFAULT 0;
ALTER TABLE orders ADD COLUMN display INTEGER NOT NULL DEFAULT 0;
ALTER TABLE orders ADD COLUMN display_quantity INTEGER NOT NULL DEFAULT 0;

-- What the fees and rewards of each account come to since the last night, when they are paid.
CREATE TABLE fees_due (
  account_id INTEGER PRIMARY KEY,
  amount INTEGER NOT NULL
) STRICT;

-- The nights that have been.
CREATE TABLE nights (
  trading_day INTEGER PRIMARY KEY,
  at INTEGER NOT NULL
) STRICT;

-- A company's business (§ News, "What a company earns"). Money a share is in 1/10,000 of a dollar.
-- 0 listed, 1 trades for the last day, 2 has left.
ALTER TABLE companies ADD COLUMN status INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN since_day INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN last_day INTEGER NOT NULL DEFAULT 0;
-- Sales of a quarter in dollars, what is left of them in hundredths of a percent, and how fast they
-- grow in a year.
ALTER TABLE companies ADD COLUMN sales INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN margin_bp INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN growth_bp INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN earned INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN expected INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN results_day INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN results_at_bp INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN will_say INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN will_expect INTEGER NOT NULL DEFAULT 0;
-- Quarters in a row that it lost money, and days in a row that its price was under a dollar.
ALTER TABLE companies ADD COLUMN losses INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN weak_days INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN dividend INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN dividend_day INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN split_into INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN split_from INTEGER NOT NULL DEFAULT 0;
ALTER TABLE companies ADD COLUMN split_day INTEGER NOT NULL DEFAULT 0;
-- How often its shares have been split or put together.
ALTER TABLE companies ADD COLUMN splits INTEGER NOT NULL DEFAULT 0;

-- Companies that are to come to the exchange.
CREATE TABLE coming (
  symbol TEXT PRIMARY KEY,
  day INTEGER NOT NULL,
  price INTEGER NOT NULL
) STRICT, WITHOUT ROWID;

-- The firms behind the simulator's large accounts: the one that is there, and those that went under.
CREATE TABLE firm_lives (
  bot TEXT NOT NULL,
  life INTEGER NOT NULL,
  name TEXT NOT NULL,
  id TEXT NOT NULL,
  began INTEGER NOT NULL,
  -- NULL for the one that is there.
  ended INTEGER,
  made INTEGER NOT NULL DEFAULT 0,
  capital INTEGER NOT NULL,
  PRIMARY KEY (bot, life)
) STRICT, WITHOUT ROWID;

-- How much a day was like one of a real exchange (§ Realism), in ten-thousandths.
CREATE TABLE realism (
  trading_day INTEGER NOT NULL,
  place INTEGER NOT NULL,
  id TEXT NOT NULL,
  value INTEGER NOT NULL,
  low INTEGER NOT NULL,
  high INTEGER NOT NULL,
  PRIMARY KEY (trading_day, place)
) STRICT, WITHOUT ROWID;
