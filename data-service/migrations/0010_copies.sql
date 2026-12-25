-- runs-with: 10
-- How far a database is, for its copies (spec 06, "Copies"): how many commits it
-- has had that were passed on, and who led when. Every database starts with none.
-- Not for the service before it: that one would change the database without a word
-- of it here, and a copy would take itself to be the same.
CREATE TABLE copied (
  only_row INTEGER PRIMARY KEY CHECK (only_row = 1),
  seq INTEGER NOT NULL
) STRICT;
INSERT INTO copied (only_row, seq) VALUES (1, 0);

CREATE TABLE terms (
  term INTEGER PRIMARY KEY,
  leader INTEGER NOT NULL,
  -- The first commit of the term.
  began INTEGER NOT NULL,
  at INTEGER NOT NULL
) STRICT;

-- An account's place on the board. Not unique, which it is all the same: a copy makes a
-- change of the whole board row by row, and an account passes through two places.
DROP INDEX leaderboard_by_account;
CREATE INDEX leaderboard_by_account ON leaderboard (period, account_id);
