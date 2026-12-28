// Dekubi log relay (Cloudflare Worker). Dekubi posts opt-in game logs here; the Discord webhook is
// the secret DISCORD_WEBHOOK, never shipped in Dekubi. Only one zip with a short message is passed
// on, mentions are disabled, and each IP may send a few uploads an hour.
//
// Website feed (D1 binding DB, schema.sql): after the zip went to Discord, the whitelisted fields
// of each game session in it (extract.mjs: game + title ID + game version, Dekubi build, OS,
// CPU/GPU, device tier, avg / 1% / 0.1% low FPS, session length, clean close or crash) become one
// row, so every game seen shows up on the website. Public API (CORS for the site's origins):
//   GET /api/games               every game with report count, best / median FPS, last seen, latest build
//   GET /api/reports[?game=<id>]  newest reports (all, or one game: title ID or name-<slug>)
//   POST /api/reports            the website's #/submit form, the same whitelist, validated
// Security, since anyone can post here:
//  - only whitelisted fields, each matched against a strict pattern (charset + length) or parsed
//    as a number in a range; nothing from a log is ever stored as free text or HTML;
//  - only two files are read from the zip, each with a hard cap on its unpacked size (zip bombs);
//  - stored summaries: at most STORE_PER_DAY uploads / WEB_PER_DAY website reports per IP per day
//    (the IP only as a salted hash, only for that counter, gone after a day), duplicates dropped;
//  - the API is JSON only, nosniff, CORS only for the website's origins, no secrets.
// Private error digest (owner + Claude only, never served by the API): per game, how often each
// log location reports <Error> / <Critical>, on which builds, one short sample line each, under
// KV keys diag:<TITLEID>. Read with: npx wrangler kv key get --binding REPORTS diag:<TITLEID>
// Full zips (private, 30 days): log:<time>-<TITLEID>-<rand>. List: npx wrangler kv key list
// --binding REPORTS --remote --prefix log: ; download: kv key get <key> --binding REPORTS --remote > x.zip
const MAX_ZIP = 10 * 1024 * 1024;
const MAX_TEXT = 1500;
const PER_HOUR = 6;
const STORE_PER_DAY = 3;
const WEB_PER_DAY = 5;
const MAX_WEB_REPORT = 4096;
const MAX_SYSTEM_INFO = 64 * 1024;
const MAX_SESSION_LOG = 16 * 1024 * 1024;
const MAX_DIAG_LOCATIONS = 60;
const ALLOWED_ORIGINS = new Set([
  "https://dekubi.github.io",
  "http://127.0.0.1:4173",
  "http://localhost:4173",
]);
import { LogExtractor, dedupeKey, safeText, num, TIERS } from "./extract.mjs";

const seen = new Map(); // ip -> [timestamps]; best effort, per worker instance

function limited(ip) {
  const now = Date.now();
  const recent = (seen.get(ip) || []).filter((t) => now - t < 3600_000);
  if (recent.length >= PER_HOUR) return true;
  recent.push(now);
  seen.set(ip, recent);
  return false;
}

function corsHeaders(request) {
  const origin = request.headers.get("origin") || "";
  const headers = {
    "content-type": "application/json; charset=utf-8",
    "x-content-type-options": "nosniff",
    "cache-control": "public, max-age=60",
    vary: "origin",
  };
  if (ALLOWED_ORIGINS.has(origin)) {
    headers["access-control-allow-origin"] = origin;
    headers["access-control-allow-methods"] = "GET, POST";
    headers["access-control-allow-headers"] = "content-type";
    headers["access-control-max-age"] = "86400";
  }
  return headers;
}

export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url);
    if (url.pathname === "/api/reports" || url.pathname === "/api/games") return handleApi(request, env, url);

    if (request.method !== "POST") return new Response("POST only", { status: 405 });
    const length = Number(request.headers.get("content-length") || 0);
    if (!length || length > MAX_ZIP + 64 * 1024) return new Response("too large", { status: 413 });
    let ip = request.headers.get("cf-connecting-ip") || "unknown";
    if (ip.includes(":")) ip = ip.split(":").slice(0, 4).join(":"); // IPv6: the /64
    if (limited(ip)) return new Response("slow down", { status: 429 });

    let form;
    try {
      form = await request.formData();
    } catch {
      return new Response("bad form", { status: 400 });
    }
    const file = form.get("files[0]");
    if (!file || typeof file === "string" || !/^Dekubi-(?:OoT-)?Log-[\w-]+\.zip$/.test(file.name) ||
        file.size > MAX_ZIP) {
      return new Response("bad file", { status: 400 });
    }
    let content = "";
    try {
      content = String(JSON.parse(form.get("payload_json") || "{}").content || "");
    } catch {}
    content = content.slice(0, MAX_TEXT);

    const zipBytes = new Uint8Array(await file.arrayBuffer());
    // Only a real zip with Dekubi's summary in it goes on to Discord (not arbitrary bytes).
    if (zipBytes.length < 30 || u32(zipBytes, 0) !== 0x04034b50 || !findEntry(zipBytes, "system-info.txt")) {
      return new Response("bad file", { status: 400 });
    }
    const out = new FormData();
    out.append("payload_json", JSON.stringify({ content, allowed_mentions: { parse: [] } }));
    out.append("files[0]", new Blob([zipBytes], { type: "application/zip" }), file.name);
    const reply = await fetch(env.DISCORD_WEBHOOK, { method: "POST", body: out });
    // The website summary comes after Discord got the log: a failure here never loses a log.
    // A public summary only when the player agreed to that wording (3.0.2+ sends public=1); a
    // 3.0.1 yes covered sending to the developers only, so its summary stays private.
    const allowPublic = form.get("dekubi_public") === "1";
    const formSummary = allowPublic ? summaryFromForm(form.get("dekubi_summary")) : null;
    if (reply.ok && env.REPORTS) {
      ctx.waitUntil(storeSummary(env, zipBytes, ip, allowPublic, formSummary).catch(() => {}));
    }
    return new Response(reply.ok ? "ok" : "relay failed", { status: reply.ok ? 200 : 502 });
  },
};

// ---------------------------------------------------------------- zip reading (two files only)

function u16(b, o) { return b[o] | (b[o + 1] << 8); }
function u32(b, o) { return (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0; }

function findEntry(zip, wanted) {
  // End of central directory: within the last 64 KiB + 22 bytes.
  for (let p = zip.length - 22; p >= Math.max(0, zip.length - 65557); --p) {
    if (u32(zip, p) !== 0x06054b50) continue;
    const count = Math.min(u16(zip, p + 10), 64);
    let q = u32(zip, p + 16);
    for (let i = 0; i < count && q + 46 <= zip.length; ++i) {
      if (u32(zip, q) !== 0x02014b50) return null;
      const method = u16(zip, q + 10);
      const compressed = u32(zip, q + 20);
      const nameLen = u16(zip, q + 28);
      const extraLen = u16(zip, q + 30);
      const commentLen = u16(zip, q + 32);
      const local = u32(zip, q + 42);
      const name = new TextDecoder().decode(zip.subarray(q + 46, q + 46 + nameLen));
      if (name === wanted) {
        if (local + 30 > zip.length || u32(zip, local) !== 0x04034b50) return null;
        const start = local + 30 + u16(zip, local + 26) + u16(zip, local + 28);
        if (start + compressed > zip.length) return null;
        return { method, data: zip.subarray(start, start + compressed) };
      }
      q += 46 + nameLen + extraLen + commentLen;
    }
    return null;
  }
  return null;
}

// Reads an entry's text line by line, stopping at `cap` unpacked bytes; calls onLine for each.
async function readLines(zip, name, cap, onLine) {
  const entry = findEntry(zip, name);
  if (!entry || (entry.method !== 0 && entry.method !== 8)) return false;
  let stream = new Blob([entry.data]).stream();
  if (entry.method === 8) stream = stream.pipeThrough(new DecompressionStream("deflate-raw"));
  const reader = stream.pipeThrough(new TextDecoderStream()).getReader();
  let total = 0;
  let rest = "";
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    total += value.length;
    if (total > cap) {
      await reader.cancel();
      return false;
    }
    const lines = (rest + value).split("\n");
    rest = lines.pop();
    if (rest.length > 65536) rest = ""; // no newline for 64 KiB: not a log line
    for (const line of lines) onLine(line);
  }
  if (rest) onLine(rest);
  return true;
}

// ---------------------------------------------------------------- strict field extraction

async function summarize(zip) {
  const x = new LogExtractor();
  const okInfo = await readLines(zip, "system-info.txt", MAX_SYSTEM_INFO, (line) => x.infoLine(line));
  if (!okInfo || !x.info.build || !x.info.gpu) return { reports: [], diag: null };

  const errors = new Map(); // titleId -> Map(location -> {count, sample})
  const okLog = await readLines(zip, "log-this-session.txt", MAX_SESSION_LOG, (line) => {
    x.logLine(line);
    const booted = x.current;
    let m;
    if (booted && (m = /<(Error|Critical)> ([A-Za-z0-9_./\\-]{1,120}:\d{1,6}:[A-Za-z0-9_~]{1,80}): (.*)$/.exec(line))) {
      const perGame = errors.get(booted.titleId) || new Map();
      const at = `${m[1]} ${m[2]}`;
      const entry = perGame.get(at) || { count: 0, sample: m[3].replace(/[\u0000-\u001f]/g, " ").slice(0, 200) };
      entry.count += 1;
      if (perGame.size < MAX_DIAG_LOCATIONS || perGame.has(at)) perGame.set(at, entry);
      errors.set(booted.titleId, perGame);
    }
  });
  const diag = { build: x.info.build, games: errors };
  return { reports: okLog ? x.results() : [], diag };
}

async function storeSummary(env, zip, ip, allowPublic = false, formSummary = null) {
  // Per-IP daily limit on stored summaries (salted hash; the counter expires after a day).
  const ipKey = await ipCounterKey("ip", ip);
  const count = Number((await env.REPORTS.get(ipKey)) || 0);
  if (count >= STORE_PER_DAY) return;
  await env.REPORTS.put(ipKey, String(count + 1), { expirationTtl: 86400 });

  // The full zip, private, for the owner and Claude to read (owner, 2026-11-24): key
  // log:<time>-<random>, deleted by KV after 30 days, never served by the API. Saved BEFORE the
  // log is parsed: parsing MBs of text can use up the Worker's CPU time, and a log that reached
  // Discord was lost that way (2026-11-25). The day-29 batch reads the game and build from the zip.
  {
    const key = `log:${new Date().toISOString().replace(/[:.]/g, "-")}-${randomHex(4)}`;
    await env.REPORTS.put(key, zip, { expirationTtl: 30 * 86400, metadata: { bytes: zip.length } });
  }

  // The app's own summary (3.0.4+) goes public before the CPU-heavy parsing below, which may be
  // cut short; parsing then feeds the private digest and, for older apps, the public rows.
  const now = new Date().toISOString();
  if (allowPublic && formSummary && env.DB) {
    await insertReport(env, { ...formSummary, gameId: formSummary.titleId, source: "log", at: now });
  }

  const { reports, diag } = await summarize(zip);
  if (diag) {
    for (const [titleId, perGame] of [...diag.games].slice(-3)) {
      const key = `diag:${titleId}`;
      const old = JSON.parse((await env.REPORTS.get(key)) || '{"uploads":0,"builds":{},"locations":{}}');
      old.uploads += 1;
      old.builds[diag.build] = (old.builds[diag.build] || 0) + 1;
      old.lastAt = now;
      for (const [at, entry] of perGame) {
        const known = old.locations[at];
        if (known) known.count += entry.count;
        else if (Object.keys(old.locations).length < MAX_DIAG_LOCATIONS) {
          old.locations[at] = { count: entry.count, sample: entry.sample, firstBuild: diag.build };
        }
      }
      await env.REPORTS.put(key, JSON.stringify(old));
    }
  }
  // Public rows only when the player agreed to the public summary (3.0.2+ sends public=1). With
  // the app's summary already stored, only the other games of that log are added here.
  if (!allowPublic || !env.DB) return;
  for (const r of reports) {
    if (formSummary && r.titleId === formSummary.titleId) continue;
    r.source = "log";
    r.at = now;
    r.gameId = r.titleId;
    await insertReport(env, r);
  }
}

// 3.0.4: the run summary the app reads from its own log and sends as dekubi_summary (the
// Worker's CPU time can't unzip and read MBs of log). Anyone can post, so every field is checked.
function summaryFromForm(text) {
  if (typeof text !== "string" || text.length > 2048) return null;
  let data;
  try {
    data = JSON.parse(text);
  } catch {
    return null;
  }
  if (!data || typeof data !== "object" || Array.isArray(data)) return null;
  const titleId = String(data.titleId ?? "");
  const gameTitle = safeText(data.gameTitle, 80);
  const gpu = safeText(data.gpu);
  const build = String(data.build ?? "");
  if (!/^[0-9A-F]{16}$/.test(titleId) || !gameTitle || !gpu || !/^v\d{1,2}(\.\d{1,3}){0,2}$/.test(build)) return null;
  const isNum = (v, min, max) => typeof v === "number" && Number.isFinite(v) && v >= min && v <= max;
  const { frames, seconds, avg, low1, low01, longestMs, over100 } = data;
  if (!isNum(frames, 1, 1e9) || !isNum(seconds, 30, 1e7) || !isNum(avg, 0, 1000) || !isNum(low1, 0, 1000) ||
      !isNum(low01, 0, 1000) || !isNum(longestMs, 0, 1e7) || !isNum(over100, 0, 1e7)) {
    return null;
  }
  return {
    titleId, gameTitle, build, gpu,
    platform: data.platform === "windows" || data.platform === "linux" ? data.platform : "unknown",
    gameVersion: safeText(data.gameVersion, 16), os: safeText(data.os, 60), cpu: safeText(data.cpu, 70),
    driver: safeText(data.driver, 40), tier: TIERS.includes(data.tier) ? data.tier : "",
    ramGb: num(data.ramGb, 1, 512), frames, runSeconds: seconds, avg, low1, low01, longestMs, over100,
    sessionSeconds: num(data.sessionSeconds, 0, 1e7),
    clean: typeof data.clean === "boolean" ? data.clean : null, settings: {},
  };
}

// ---------------------------------------------------------------- D1 store and public API

function randomHex(bytes) {
  return [...crypto.getRandomValues(new Uint8Array(bytes))].map((b) => b.toString(16).padStart(2, "0")).join("");
}

async function ipCounterKey(prefix, ip) {
  const day = new Date().toISOString().slice(0, 10);
  if (ip.includes(":")) ip = ip.split(":").slice(0, 4).join(":"); // IPv6: the /64
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(`dekubi-${day}-${ip}`));
  return `${prefix}:` + [...new Uint8Array(digest)].slice(0, 12).map((b) => b.toString(16).padStart(2, "0")).join("");
}

const COLUMNS = ["id", "dedupe", "game_id", "title_id", "game_title", "game_version", "build", "os", "platform",
  "cpu", "gpu", "driver", "ram_gb", "tier", "avg", "low1", "low01", "frames", "run_seconds", "longest_ms",
  "over100", "session_seconds", "clean", "settings", "source", "at"];

async function insertReport(env, r) {
  r.dedupe = await dedupeKey(r);
  r.id = `${r.source === "web" ? "web" : "live"}-${Date.now().toString(36)}-${randomHex(4)}`;
  const clean = r.clean === true ? 1 : r.clean === false ? 0 : null;
  const values = [r.id, r.dedupe, r.gameId, r.titleId || null, r.gameTitle, r.gameVersion || null, r.build || null,
    r.os || null, r.platform || null, r.cpu || null, r.gpu || null, r.driver || null, r.ramGb ?? null,
    TIERS.includes(r.tier) ? r.tier : null, r.avg ?? null, r.low1 ?? null, r.low01 ?? null, r.frames ?? null,
    r.runSeconds ?? null, r.longestMs ?? null, r.over100 ?? null, r.sessionSeconds ?? null, clean,
    JSON.stringify(r.settings || {}), r.source, r.at];
  const result = await env.DB.prepare(
    `INSERT OR IGNORE INTO reports (${COLUMNS.join(", ")}) VALUES (${COLUMNS.map(() => "?").join(", ")})`,
  ).bind(...values).run();
  return result.meta.changes > 0 ? r.id : null;
}

function rowToJson(r) {
  let settings = {};
  try { settings = JSON.parse(r.settings || "{}"); } catch {}
  return {
    id: r.id, gameId: r.game_id, titleId: r.title_id || "", gameTitle: r.game_title,
    gameVersion: r.game_version || "", build: r.build || "", os: r.os || "", platform: r.platform || "unknown",
    cpu: r.cpu || "", gpu: r.gpu || "", driver: r.driver || "", ramGb: r.ram_gb, tier: r.tier || "",
    avg: r.avg, low1: r.low1, low01: r.low01, frames: r.frames,
    seconds: r.run_seconds, // the name the 3.0.1 site reads
    runSeconds: r.run_seconds, longestMs: r.longest_ms, over100: r.over100, sessionSeconds: r.session_seconds,
    clean: r.clean === null ? null : r.clean === 1, settings, source: r.source, at: r.at,
  };
}

async function listGames(env) {
  const { results } = await env.DB.prepare(`
    SELECT r.game_id, COUNT(*) AS reports, MAX(r.avg) AS best_fps, MAX(r.at) AS last_seen,
           SUM(CASE WHEN r.clean = 0 THEN 1 ELSE 0 END) AS crashes,
           SUM(CASE WHEN r.avg IS NOT NULL THEN 1 ELSE 0 END) AS runs,
           (SELECT game_title FROM reports x WHERE x.game_id = r.game_id ORDER BY x.at DESC LIMIT 1) AS title,
           (SELECT title_id FROM reports x WHERE x.game_id = r.game_id ORDER BY x.at DESC LIMIT 1) AS title_id,
           (SELECT build FROM reports x WHERE x.game_id = r.game_id AND x.build IS NOT NULL
              ORDER BY x.at DESC LIMIT 1) AS latest_build,
           (SELECT game_version FROM reports x WHERE x.game_id = r.game_id AND x.game_version IS NOT NULL
              AND x.game_version != '' ORDER BY x.at DESC LIMIT 1) AS latest_game_version
    FROM reports r GROUP BY r.game_id ORDER BY last_seen DESC LIMIT 1000`).all();
  const fps = await env.DB.prepare(
    "SELECT game_id, avg FROM reports WHERE avg IS NOT NULL ORDER BY game_id, avg").all();
  const byGame = new Map();
  for (const row of fps.results) {
    if (!byGame.has(row.game_id)) byGame.set(row.game_id, []);
    byGame.get(row.game_id).push(row.avg);
  }
  const median = (a) => !a || !a.length ? null
    : a.length % 2 ? a[(a.length - 1) / 2] : Math.round(((a[a.length / 2 - 1] + a[a.length / 2]) / 2) * 10) / 10;
  return results.map((g) => ({
    gameId: g.game_id, titleId: g.title_id || "", title: g.title, reports: g.reports, runs: g.runs,
    bestFps: g.best_fps, medianFps: median(byGame.get(g.game_id)), lastSeen: g.last_seen,
    latestBuild: g.latest_build || "", latestGameVersion: g.latest_game_version || "", crashes: g.crashes,
  }));
}

async function listReports(env, gameId) {
  const query = gameId
    ? env.DB.prepare("SELECT * FROM reports WHERE game_id = ? ORDER BY at DESC LIMIT 200").bind(gameId)
    : env.DB.prepare("SELECT * FROM reports ORDER BY at DESC LIMIT 300");
  const { results } = await query.all();
  return results.map(rowToJson);
}

const WEB_PLATFORMS = { windows: "windows", "rog-ally": "windows", "legion-go": "windows", "msi-claw": "windows",
  linux: "linux", "steam-deck": "linux", "linux-pc": "linux" };

// A report from the website's #/submit page: the same whitelist as a shared log, nothing else
// (no free text, no Markdown, no handle). Returns null when any field is off.
function validateWebReport(body) {
  if (!body || typeof body !== "object" || Array.isArray(body)) return null;
  const gameTitle = safeText(body.gameTitle, 80);
  const titleId = body.titleId ? String(body.titleId) : "";
  const build = String(body.build || "");
  const gpu = safeText(body.gpu);
  if (!gameTitle || (titleId && !/^[0-9A-F]{16}$/.test(titleId)) ||
      !/^v\d{1,2}(\.\d{1,3}){0,2}$/.test(build) || !gpu) {
    return null;
  }
  const optNum = (key, min, max) => {
    if (body[key] === undefined || body[key] === null || body[key] === "") return { ok: true, v: null };
    const v = num(body[key], min, max);
    return { ok: v !== null, v };
  };
  const avg = optNum("avg", 0, 1000), low1 = optNum("low1", 0, 1000), low01 = optNum("low01", 0, 1000);
  const session = optNum("sessionSeconds", 0, 1e7), ram = optNum("ramGb", 1, 512);
  if (![avg, low1, low01, session, ram].every((n) => n.ok)) return null;
  const textOk = (key, max) => body[key] === undefined || body[key] === "" || safeText(body[key], max) !== "";
  if (!textOk("gameVersion", 16) || !textOk("os", 60) || !textOk("cpu", 70) || !textOk("driver", 40)) return null;
  if (body.tier && !TIERS.includes(body.tier)) return null;
  if (body.clean !== undefined && body.clean !== null && typeof body.clean !== "boolean") return null;
  const slug = gameTitle.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "").slice(0, 60);
  if (!titleId && !slug) return null;
  return {
    gameId: titleId || `name-${slug}`, titleId, gameTitle, gameVersion: safeText(body.gameVersion, 16), build,
    os: safeText(body.os, 60), platform: WEB_PLATFORMS[body.platform] || "unknown", cpu: safeText(body.cpu, 70),
    gpu, driver: safeText(body.driver, 40), ramGb: ram.v, tier: body.tier || "", avg: avg.v, low1: low1.v,
    low01: low01.v, frames: null, runSeconds: null, longestMs: null, over100: null, sessionSeconds: session.v,
    clean: typeof body.clean === "boolean" ? body.clean : null, settings: {}, source: "web",
    at: new Date().toISOString(),
  };
}

async function handleApi(request, env, url) {
  const headers = corsHeaders(request);
  if (request.method === "OPTIONS") return new Response(null, { status: 204, headers });
  const json = (data, status = 200) => new Response(JSON.stringify(data), { status, headers });
  if (!env.DB) return json({ error: "store offline" }, 503);

  if (url.pathname === "/api/games") {
    if (request.method !== "GET") return json({ error: "GET only" }, 405);
    return json(await listGames(env));
  }
  if (request.method === "GET") {
    const game = url.searchParams.get("game") || "";
    if (game && !/^(?:[0-9A-F]{16}|name-[a-z0-9-]{1,60})$/.test(game)) return json({ error: "bad game id" }, 400);
    return json(await listReports(env, game));
  }
  if (request.method !== "POST") return json({ error: "GET or POST" }, 405);

  // POST: website reports. Browsers only from the site's origins; small JSON; per-IP caps.
  const noStore = { ...headers, "cache-control": "no-store" };
  const reply = (data, status) => new Response(JSON.stringify(data), { status, headers: noStore });
  if (!ALLOWED_ORIGINS.has(request.headers.get("origin") || "")) return reply({ error: "origin" }, 403);
  if (!/^application\/json\b/.test(request.headers.get("content-type") || "")) return reply({ error: "json only" }, 415);
  const length = Number(request.headers.get("content-length") || 0);
  if (length > MAX_WEB_REPORT) return reply({ error: "too large" }, 413);
  const ip = request.headers.get("cf-connecting-ip") || "unknown";
  if (limited(ip)) return reply({ error: "slow down" }, 429);
  let body;
  try {
    const text = await request.text();
    if (text.length > MAX_WEB_REPORT) return reply({ error: "too large" }, 413);
    body = JSON.parse(text);
  } catch {
    return reply({ error: "bad json" }, 400);
  }
  const report = validateWebReport(body);
  if (!report) return reply({ error: "invalid report" }, 400);
  const ipKey = await ipCounterKey("ipw", ip);
  const count = Number((await env.REPORTS.get(ipKey)) || 0);
  if (count >= WEB_PER_DAY) return reply({ error: "daily limit" }, 429);
  await env.REPORTS.put(ipKey, String(count + 1), { expirationTtl: 86400 });
  const id = await insertReport(env, report);
  return reply(id ? { ok: true, id, gameId: report.gameId } : { ok: true, duplicate: true }, id ? 201 : 200);
}
