# dekubi Website (`Fritchii/website/`)

Companion website for **Dekubi Ally** — emerald-obsidian theme, zero build step, zero npm dependencies, hash-routed static SPA (`#/`), with live Markdown rendering and proven telemetry runs extracted from `Fritchii/Logs/`.

## File Layout
- `index.html` — App shell, fonts (`Space Grotesk`, `Plus Jakarta Sans`, `JetBrains Mono`), favicon (`dekubi.ico`), top notice (`v3.0.0 is almost out`), floating nav bar, and footer crediting **Lichii** & **Fritchii**.
- `styles.css` — Emerald-obsidian theme, Dekubi Performance Overlay hero card, Bento feature strip, Card/Table catalog views, 2-column telemetry cards, and `.md-prose` Markdown styling.
- `app.js` — Client-side hash router (`#/`, `#/reports`, `#/reports/:id`, `#/games/:slug`, `#/changelog`, `#/guide`, `#/downloads`, `#/submit`, `#/privacy`), local `user/log/eden_log.txt` parser, and live GitHub Releases fetch (`https://api.github.com/repos/Dekubi/Dekubi-Ally/releases`).
- `data.js` — Tracked game catalog, build list, release fallback notes, and **8 log-verified runs** parsed directly from `Fritchii/Logs/Dekubi-*.zip` (no fake data).
- `markdown.js` — Safe, zero-dependency Markdown renderer used by `#/changelog`, `#/submit` (Write/Preview toggle), and `#/reports/:id`.
- `content/whats-new.md` — Copied from `src/yuzu/dekubi/whats-new.md`; rendered live on `#/changelog`.
- `server.mjs` — Local static dev server (`PORT=4173` by default).

## Run Locally
```powershell
node C:\Users\User\projects\Fritchii\website\server.mjs
```
Open `http://127.0.0.1:4173`.

## Handoff Notes for Claude — Making It Work in Production

1. **Sync `whats-new.md` before publishing:**
   Whenever `src/yuzu/dekubi/whats-new.md` is updated (e.g. when `v3.0.0` ships), copy it to `website/content/whats-new.md` and update the top notice in `website/index.html` + `BUILDS` / `RELEASES_FALLBACK` in `website/data.js`.

2. **Deploy Static Frontend (Zero Build Step):**
   - **GitHub Pages**: Publish the `website/` folder via a GitHub Actions `actions/deploy-pages` workflow (or Cloudflare Pages / Netlify with publish directory `website`).
   - Because routing uses hash URLs (`#/reports`, `#/changelog`, etc.), deep links work out-of-the-box on GitHub Pages with no server rewrite rules needed.
   - Note: In `website/app.js`, `/content/whats-new.md` and `/favicon.ico` and `/styles.css` currently use root-relative paths (`/...`). If deploying to a GitHub Pages **project subpath** like `https://dekubi.github.io/Dekubi-Ally/`, switch those to relative paths (`./styles.css`, `./app.js`, `./favicon.ico`, `./content/whats-new.md`) so assets resolve under the repo subpath.

3. **Make Community Report Submissions Persistent (Shared Backend):**
   - Right now, `#/submit` parses `user/log/eden_log.txt` 100% locally in the browser and stores submitted reports in `localStorage` (`loadUserReports()` / `saveUserReport()` in `website/app.js`).
   - To make submitted reports shared across all visitors, wire `website/app.js` to a tiny API endpoint (e.g., a Cloudflare Worker + D1/KV, or alongside the existing relay in `docs/log_relay/`):
     - `GET /api/reports` → return JSON array of verified/submitted reports (merged with `INITIAL_REPORTS`).
     - `POST /api/reports` → validate fields (never accept raw log files or secrets), rate-limit, and store the report JSON.
   - Never put any webhook URLs or API secrets in `website/` frontend files.

4. **Updating Proven Log Benchmarks:**
   - Verified runs in `website/data.js` (`INITIAL_REPORTS`) come from `Fritchii/Logs/Dekubi-*.zip` (`system-info.txt` + `Run summary:` in `log-this-session.txt`).
   - Keep `INITIAL_REPORTS` strictly backed by real log archives — do not add synthetic/fake reports.
