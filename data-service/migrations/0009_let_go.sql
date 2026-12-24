-- runs-with: 9
-- What is let go of of a simulated trader (spec 06, "Retention"). It trades all
-- day, so its executions are kept for some hours only: here is what those that
-- are no longer there came to, so that balances and positions stay what the
-- starting balances, the executions, the adjustments and these give. Not for the
-- service before it: that one would take the balances for wrong.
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
