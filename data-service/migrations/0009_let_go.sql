-- runs-with: 9
-- What the executions that are no longer kept came to, by account (spec 06,
-- "Retention"): a simulated trader's are kept for some hours, a person's up to a
-- number of them. Balances and positions stay what the starting balances, the
-- executions, the adjustments and these give. Not for the service before it: that
-- one would take the balances for wrong.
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
