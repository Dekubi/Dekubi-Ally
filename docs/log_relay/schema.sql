-- Dekubi game reports (D1 binding DB). Only whitelisted fields from extract.mjs or the website's
-- validated form; never raw logs, user names, paths or IPs.
CREATE TABLE IF NOT EXISTS reports (
  id TEXT PRIMARY KEY,
  dedupe TEXT UNIQUE NOT NULL,
  game_id TEXT NOT NULL,          -- title ID, or "name-<slug>" for a website report without one
  title_id TEXT,
  game_title TEXT NOT NULL,
  game_version TEXT,
  build TEXT,
  os TEXT,
  platform TEXT,                  -- windows | linux | unknown
  cpu TEXT,
  gpu TEXT,
  driver TEXT,
  ram_gb REAL,
  tier TEXT,                      -- deck | ally | low | mid | high | pc
  avg REAL,
  low1 REAL,
  low01 REAL,
  frames INTEGER,
  run_seconds INTEGER,
  longest_ms REAL,
  over100 INTEGER,
  session_seconds INTEGER,
  clean INTEGER,                  -- 1 clean close, 0 crash / no clean stop, NULL unknown
  settings TEXT,                  -- JSON of a few whitelisted setting values
  source TEXT NOT NULL,           -- log | backfill | web
  at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS reports_game_at ON reports (game_id, at);
CREATE INDEX IF NOT EXISTS reports_at ON reports (at);
