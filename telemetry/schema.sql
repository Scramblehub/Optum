-- Optum Audit beta telemetry (telemetry/README.md). No IP address, no user agent, no personal data:
-- what the app sends is checked field by field by the Worker before it lands here. Kept 90 days.
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  received TEXT NOT NULL,          -- when it arrived, UTC, to the minute
  install TEXT NOT NULL,           -- the app's random install id (reset by "Forget everything")
  app TEXT NOT NULL,               -- the app's version
  os TEXT NOT NULL,                -- linux, windows, macos
  event TEXT NOT NULL,             -- start, scan, report, error, forget
  data TEXT NOT NULL               -- the event's checked fields, as JSON
);
CREATE INDEX IF NOT EXISTS events_received ON events (received);
CREATE INDEX IF NOT EXISTS events_install ON events (install);
