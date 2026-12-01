-- runs-with: 3
-- Accounts that change (spec 06): guests, GitHub sign-in, reset and merge.
-- Not for the service before it: that one would give a merged account's
-- trades to the account that no longer exists.

-- A guest that was merged into a GitHub account: what it had and what its
-- orders still trade belong to that account. Balances and positions are kept
-- for the account that owns, never for one that was merged.
ALTER TABLE accounts ADD COLUMN merged_into INTEGER REFERENCES accounts (account_id);
-- A guest that was given up at sign-in.
ALTER TABLE accounts ADD COLUMN closed_at INTEGER;
-- Counts the account's events (`AccountEvent.event_seq`).
ALTER TABLE accounts ADD COLUMN event_seq INTEGER NOT NULL DEFAULT 0;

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

-- The changes that were asked for, by the key the asker chose: the same key
-- again is answered with what the change gave and is not made twice.
CREATE TABLE account_requests (
  request_key INTEGER PRIMARY KEY,
  action INTEGER NOT NULL,
  account_id INTEGER NOT NULL,
  existed INTEGER NOT NULL DEFAULT 0,
  time INTEGER NOT NULL
) STRICT;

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
  PRIMARY KEY (account_id, event_seq)
) STRICT, WITHOUT ROWID;
CREATE INDEX account_events_unpublished ON account_events (published) WHERE published = 0;
