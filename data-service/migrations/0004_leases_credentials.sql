-- Leases and credentials (spec 06).

-- Which gateway holds each active account, and until when (Unix nanoseconds).
-- `wanted_by` is the gateway that asked for the account while it was held:
-- the holder has been told to let go (kick) once for it.
CREATE TABLE leases (
  account_id INTEGER PRIMARY KEY,
  gateway_id INTEGER NOT NULL,
  expires_at INTEGER NOT NULL,
  wanted_by INTEGER NOT NULL DEFAULT 0
) STRICT;

-- FIX credentials and API tokens. No secret is kept: a FIX password as its
-- argon2id hash, a token as the SHA-256 of the whole token.
CREATE TABLE credentials (
  credential_id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts (account_id),
  kind TEXT NOT NULL CHECK (kind IN ('fix', 'token')),
  -- A FIX credential's SenderCompID; of a token, its first characters, for display.
  identity TEXT NOT NULL,
  secret_hash TEXT NOT NULL,
  label TEXT NOT NULL DEFAULT '',
  -- 0 read, 1 trade.
  scope INTEGER NOT NULL DEFAULT 1 CHECK (scope IN (0, 1)),
  cancel_on_disconnect INTEGER NOT NULL DEFAULT 0,
  request_key INTEGER NOT NULL UNIQUE,
  created_at INTEGER NOT NULL,
  last_used_at INTEGER NOT NULL DEFAULT 0,
  revoked_at INTEGER
) STRICT;
CREATE INDEX credentials_by_account ON credentials (account_id, credential_id);
CREATE UNIQUE INDEX credentials_fix_identity ON credentials (identity) WHERE kind = 'fix';
CREATE UNIQUE INDEX credentials_token_hash ON credentials (secret_hash) WHERE kind = 'token';

-- The gateway an event is for; 0 for every gateway that holds the account.
ALTER TABLE account_events ADD COLUMN gateway_id INTEGER NOT NULL DEFAULT 0;
