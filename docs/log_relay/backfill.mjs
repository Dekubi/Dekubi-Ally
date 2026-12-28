// Dekubi Ally Project: reads Dekubi log exports already on disk (zips, or folders holding
// system-info.txt + log-this-session.txt) and writes only the whitelisted fields (extract.mjs)
// as SQL for the relay's D1 database. Nothing else from the logs leaves this machine.
//   node backfill.mjs <folder>... [--out backfill.sql] [--kv old-reports.json]
//   npx wrangler d1 execute dekubi-games --remote --file backfill.sql
import { readFileSync, readdirSync, statSync, writeFileSync, existsSync } from "node:fs";
import { join } from "node:path";
import { inflateRawSync } from "node:zlib";
import { extractText, dedupeKey, safeText, num, TIERS } from "./extract.mjs";

const args = process.argv.slice(2);
const opt = (name) => {
  const i = args.indexOf(name);
  if (i < 0) return null;
  const v = args[i + 1];
  args.splice(i, 2);
  return v;
};
const outPath = opt("--out") || "backfill.sql";
const kvPath = opt("--kv");

function zipEntries(buf, wanted) {
  const out = {};
  for (let p = buf.length - 22; p >= Math.max(0, buf.length - 65557); --p) {
    if (buf.readUInt32LE(p) !== 0x06054b50) continue;
    let q = buf.readUInt32LE(p + 16);
    for (let i = 0, n = buf.readUInt16LE(p + 10); i < n && q + 46 <= buf.length; ++i) {
      if (buf.readUInt32LE(q) !== 0x02014b50) break;
      const method = buf.readUInt16LE(q + 10), size = buf.readUInt32LE(q + 20);
      const nameLen = buf.readUInt16LE(q + 28), extra = buf.readUInt16LE(q + 30), comment = buf.readUInt16LE(q + 32);
      const local = buf.readUInt32LE(q + 42);
      const name = buf.subarray(q + 46, q + 46 + nameLen).toString("utf8");
      if (wanted.includes(name) && buf.readUInt32LE(local) === 0x04034b50) {
        const start = local + 30 + buf.readUInt16LE(local + 26) + buf.readUInt16LE(local + 28);
        const data = buf.subarray(start, start + size);
        out[name] = (method === 8 ? inflateRawSync(data) : data).toString("utf8");
      }
      q += 46 + nameLen + extra + comment;
    }
    break;
  }
  return out;
}

const sources = [];
function walk(dir) {
  const names = readdirSync(dir);
  if (names.includes("system-info.txt") && names.includes("log-this-session.txt")) {
    sources.push({ name: dir, info: readFileSync(join(dir, "system-info.txt"), "utf8"),
                   log: readFileSync(join(dir, "log-this-session.txt"), "utf8") });
  }
  for (const n of names) {
    const p = join(dir, n);
    const st = statSync(p);
    if (st.isDirectory()) walk(p);
    else if (/\.zip$/i.test(n)) {
      try {
        const e = zipEntries(readFileSync(p), ["system-info.txt", "log-this-session.txt"]);
        if (e["system-info.txt"] && e["log-this-session.txt"]) {
          sources.push({ name: p, info: e["system-info.txt"], log: e["log-this-session.txt"] });
        }
      } catch (err) {
        console.warn(`skip ${p}: ${err.message}`);
      }
    }
  }
}
for (const dir of args) if (existsSync(dir)) walk(dir);

const rows = new Map();
for (const s of sources) {
  for (const r of extractText(s.info, s.log)) {
    r.source = "backfill";
    r.at = r.madeAt || new Date(statSync(s.name).mtimeMs).toISOString();
    r.dedupe = await dedupeKey(r);
    r.id = "bf-" + r.dedupe.slice(0, 16);
    rows.set(r.dedupe, r);
  }
}

// The relay's older public summaries (KV key "reports", players said yes to the public
// summary): same fields where they exist.
if (kvPath) {
  for (const s of JSON.parse(readFileSync(kvPath, "utf8"))) {
    if (!/^[0-9A-F]{16}$/.test(String(s.titleId)) || !safeText(s.gameTitle)) continue;
    const r = {
      titleId: s.titleId, gameTitle: safeText(s.gameTitle, 80), gameVersion: "",
      build: /^v\d{1,2}(\.\d{1,3}){0,2}$/.test(s.build) ? s.build : "", os: "",
      platform: ["windows", "linux"].includes(s.platform) ? s.platform : "unknown", cpu: "",
      gpu: safeText(s.gpu), driver: safeText(s.driver, 40), ramGb: num(s.ramGb, 1, 512), tier: "",
      avg: num(s.avg, 0, 1000), low1: num(s.low1, 0, 1000), low01: num(s.low01, 0, 1000),
      frames: num(s.frames, 1, 1e9), runSeconds: num(s.seconds, 1, 1e7), longestMs: num(s.longestMs, 0, 1e7),
      over100: num(s.over100, 0, 1e7), sessionSeconds: null, clean: null, source: "log",
      at: Number.isFinite(Date.parse(s.at)) ? new Date(s.at).toISOString() : new Date().toISOString(),
      settings: {},
    };
    if (!r.gpu || !r.build) continue;
    r.dedupe = await dedupeKey(r);
    r.id = /^live-[a-z0-9-]{4,40}$/.test(String(s.id)) ? s.id : "kv-" + r.dedupe.slice(0, 16);
    rows.set(r.dedupe, r);
  }
}

const sql = (v) => v === null || v === undefined ? "NULL"
  : typeof v === "number" ? String(v) : typeof v === "boolean" ? (v ? "1" : "0")
  : `'${String(v).replace(/'/g, "''")}'`;
const COLS = ["id", "dedupe", "game_id", "title_id", "game_title", "game_version", "build", "os", "platform",
  "cpu", "gpu", "driver", "ram_gb", "tier", "avg", "low1", "low01", "frames", "run_seconds", "longest_ms",
  "over100", "session_seconds", "clean", "settings", "source", "at"];
const lines = [...rows.values()].map((r) => {
  const tier = TIERS.includes(r.tier) ? r.tier : null;
  const vals = [r.id, r.dedupe, r.titleId, r.titleId, r.gameTitle, r.gameVersion, r.build, r.os, r.platform,
    r.cpu, r.gpu, r.driver, r.ramGb, tier, r.avg, r.low1, r.low01, r.frames, r.runSeconds, r.longestMs,
    r.over100, r.sessionSeconds, r.clean, JSON.stringify(r.settings || {}), r.source, r.at];
  return `INSERT OR IGNORE INTO reports (${COLS.join(", ")}) VALUES (${vals.map(sql).join(", ")});`;
});
writeFileSync(outPath, lines.join("\n") + "\n");
const games = new Set([...rows.values()].map((r) => r.gameTitle));
console.log(`${sources.length} logs read, ${rows.size} reports, ${games.size} games: ${[...games].join("; ")}`);
console.log(`wrote ${outPath}`);
