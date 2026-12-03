# Optum Audit beta telemetry

Where Optum Audit's anonymous usage data goes, when a tester agrees to send it (asked once on first start,
with equal Yes and No buttons; changeable at the bottom of the app's page).

- **Sent (only after yes):** app start; a scan's counts (tools found, used, website-only, sources read, how
  long it took); a report's counts and the catalog names of the tools included; errors with paths and
  addresses removed; "forget everything". With the app's version, the system (linux, windows) and a random
  install id that "forget everything" deletes.
- **Never sent:** browser history or any site; statements, amounts, merchants or anything about billing;
  the report; tools marked personal or typed in by hand; names, emails, files or paths.
- **Checked twice:** the app builds every event itself (`Core/src/app.cpp`) and its page only relays it;
  this Worker refuses any event, field or value not on its list (`src/worker.js`, tested by `test.mjs`).
- **Stored:** in a D1 database, without the sender's IP address or user agent (request logs are off),
  for 90 days; a daily cron deletes older events.

Set up (once, on the Cloudflare account that has optumssc.com):

    cd telemetry
    npx wrangler d1 create optum-telemetry          # put its id in wrangler.toml
    npx wrangler d1 execute optum-telemetry --remote --file schema.sql
    npx wrangler deploy                             # the Worker on telemetry.optumssc.com

Read it: `npx wrangler d1 execute optum-telemetry --remote --command "SELECT event, count(*) FROM events GROUP BY event"`.

**Status (2026-12-02):** deployed on telemetry.optumssc.com (database `optum-telemetry`), tested live: an
event from the app's address stored, another site's refused, an amount refused; the test event deleted.
The daily 90-day clean-up isn't scheduled yet: Cloudflare needs the account's workers.dev subdomain
first (open Workers & Pages in the dashboard once), then `npx wrangler deploy` here adds it. It must
be done within 90 days of the first real event, so nothing is kept longer than promised.
