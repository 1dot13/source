-- D1 schema for the crash reports sgp::processCrashTelemetry uploads.
--
--   wrangler d1 execute ja2-crashes --remote --file=schema.sql
--
-- One row per report, holding what the report said. Everything derived from it
-- is in views.sql, which only the local copy pull.mjs makes ever runs: the views
-- read thousands of rows per report, which D1 bills against its daily quota.
--
-- The frame names are the one thing here that was derived before it arrived:
-- the client resolved them against the PDB beside its exe, and nothing
-- downstream can resolve them again.

CREATE TABLE IF NOT EXISTS reports (
  id          TEXT PRIMARY KEY,  -- sha-256 of the uploaded text
  received_at INTEGER NOT NULL,  -- our clock, epoch seconds
  reported_at TEXT,              -- the report's own "time" line, UTC; the player's clock
  build       TEXT,              -- names the commit
  image       INTEGER,           -- the exe's TimeDateStamp: names the binary
  code        TEXT,              -- C0000005, ...
  esp         INTEGER,
  ebp         INTEGER,           -- eip is frame 0
  av_kind     TEXT,              -- read | write | execute
  av_addr     INTEGER,
  handle      TEXT,              -- the player's optional self-chosen HANDLE
  modules     TEXT NOT NULL,     -- JSON [{n,b,s}] in load order; b is per run (ASLR)
  frames      TEXT NOT NULL,     -- JSON [{a,s?,i?}], index = frame number: a the
                                 -- address, s where the code is ("func  file:line"),
                                 -- i each function that was inlined into, outward
  raw         TEXT               -- the whole text, only when a line did not parse
);

-- No secondary indexes: D1 bills index entries as rows written, and a table
-- this size scans fast. Add one when a query is actually slow.

-- Releases, one row per tag, added by hand when a tag ships. A report's build
-- is the commit's short SHA, so the tag a report belongs to is a join.
CREATE TABLE IF NOT EXISTS releases (
  tag         TEXT PRIMARY KEY,  -- v6
  sha         TEXT NOT NULL,     -- the full commit SHA the tag points at
  released_at TEXT NOT NULL      -- YYYY-MM-DD
);
