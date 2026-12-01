-- How a keyed change ended (spec 06): 0 done, 1 not found, 2 invalid. A
-- change that was refused is remembered like one that was made, so that the
-- same request arriving again later is refused again and not carried out
-- because things have changed meanwhile. Credential changes that were
-- refused are kept here too, with actions from 100.
ALTER TABLE account_requests ADD COLUMN status INTEGER NOT NULL DEFAULT 0;
