-- What the shares of a position cost (spec 06, "Balances and positions"): the
-- sum of what was paid for those still held, in price units. A purchase adds
-- its price for each share; a sale takes away the same part of the cost as of
-- the shares; shares given other than by a trade cost nothing.
ALTER TABLE positions ADD COLUMN cost INTEGER NOT NULL DEFAULT 0;
