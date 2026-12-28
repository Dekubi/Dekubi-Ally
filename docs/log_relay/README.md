# Dekubi log relay

Players' opt-in OoT logs go to this relay. Only the relay holds the Discord webhook, as a secret, so it never appears in Dekubi's source or exe.

## 1. Replace the leaked webhook (do this first)
The old webhook's token was built into the v1.1.6 beta exe. Anyone with that exe can read it.
1. In Discord, open Server Settings > Integrations > Webhooks.
2. **Delete** the old webhook.
3. Create a new one for the same channel and copy its URL.

## 2. Deploy the relay (free Cloudflare Workers)
1. Make a free account at dash.cloudflare.com, then go to Workers & Pages > Create > Worker.
2. Replace the worker code with `worker.js` from this folder and deploy.
3. In the worker's Settings > Variables and Secrets, add a **Secret** named `DISCORD_WEBHOOK` whose value is the new webhook URL.
4. Note the worker's address, e.g. `https://dekubi-logs.<you>.workers.dev`.

## 3. Build Dekubi with the relay
Configure once in test-ninja:
`cmake -DDEKUBI_LOG_RELAY_URL=https://dekubi-logs.<you>.workers.dev .`

The build refuses a Discord webhook URL here. With an empty URL, Dekubi sends nothing.

## What players get
- Dekubi asks once: "may Dekubi send its log and a short system summary ...". The answer is No unless they agree.
- Logs are sent only after a Yes, when OoT stops or hits an error.
- Windows user names and PC names are scrubbed before sending.
- `share_logs` in the settings file turns it on or off later.

## Game database (website)
Every game in a shared log (public-summary yes only) and every #/submit report becomes a row in the
D1 database `dekubi-games` (`schema.sql`, whitelisted fields only: game + title ID + version, Dekubi
build, OS, CPU/GPU, device tier, avg / 1% / 0.1% low FPS, session length, clean close).
- Public API: `GET /api/games`, `GET /api/reports[?game=<titleId|name-slug>]`, `POST /api/reports`.
- Deploy with the local wrangler (no npx): `npm ci` once, then `./node_modules/.bin/wrangler deploy`.
- Self-check without wrangler: `node test.mjs [some-log.zip]`.
- Backfill logs on disk: `node backfill.mjs <folders> --out backfill.sql`, then load it with
  `cf d1 query <database-id> --sql "..."` (or `wrangler d1 execute dekubi-games --remote --file backfill.sql`).
