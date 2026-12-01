-- The leaderboard (spec 06): human accounts by return, worked out every 10 s.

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
CREATE UNIQUE INDEX leaderboard_by_account ON leaderboard (period, account_id);

-- When it was worked out, for which trading day, and how many accounts are on it.
CREATE TABLE leaderboard_run (
  only_row INTEGER PRIMARY KEY CHECK (only_row = 1),
  computed_at INTEGER NOT NULL,
  day INTEGER NOT NULL,
  accounts INTEGER NOT NULL
) STRICT;
