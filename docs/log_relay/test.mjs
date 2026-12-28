// Self-check for the relay without wrangler: runs worker.js against node:sqlite (as D1), an
// in-memory KV and a fake Discord.  node test.mjs [log.zip]
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { DatabaseSync } from "node:sqlite";
import { deflateRawSync } from "node:zlib";
import worker from "./worker.js";

const sqlite = new DatabaseSync(":memory:");
sqlite.exec(readFileSync(new URL("./schema.sql", import.meta.url), "utf8"));
const DB = {
  prepare(sql) {
    const stmt = sqlite.prepare(sql);
    let args = [];
    const api = {
      bind: (...a) => { args = a; return api; },
      run: async () => ({ meta: { changes: Number(stmt.run(...args).changes) } }),
      all: async () => ({ results: stmt.all(...args) }),
    };
    return api;
  },
};
const kv = new Map();
const REPORTS = {
  get: async (k) => kv.get(k) ?? null,
  put: async (k, v) => { kv.set(k, v); },
};
let discord = 0;
globalThis.fetch = async () => { discord++; return new Response("ok"); };
const env = { DB, REPORTS, DISCORD_WEBHOOK: "http://discord.invalid/hook" };

async function call(path, init = {}) {
  const pending = [];
  const res = await worker.fetch(new Request("http://relay" + path, init), env, { waitUntil: (p) => pending.push(p) });
  await Promise.all(pending);
  return res;
}

// A minimal zip (deflate) holding the two files the relay reads.
function zip(files) {
  const parts = [], central = [];
  let offset = 0;
  for (const [name, text] of Object.entries(files)) {
    const data = deflateRawSync(Buffer.from(text)), n = Buffer.from(name);
    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0); local.writeUInt16LE(8, 8);
    local.writeUInt32LE(data.length, 18); local.writeUInt16LE(n.length, 26);
    const cd = Buffer.alloc(46);
    cd.writeUInt32LE(0x02014b50, 0); cd.writeUInt16LE(8, 10); cd.writeUInt32LE(data.length, 20);
    cd.writeUInt16LE(n.length, 28); cd.writeUInt32LE(offset, 42);
    parts.push(local, n, data); central.push(cd, n);
    offset += 30 + n.length + data.length;
  }
  const cdBuf = Buffer.concat(central), end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50, 0); end.writeUInt16LE(central.length / 2, 8); end.writeUInt16LE(central.length / 2, 10);
  end.writeUInt32LE(cdBuf.length, 12); end.writeUInt32LE(offset, 16);
  return Buffer.concat([...parts, cdBuf, end]);
}

const info = `Dekubi log export, made 2026-12-07 10:00\nVersion: Dekubi v3.0.4 | HEAD-abcdef1234\nOS: Windows 11 Version 26H2 (Build 26300.10075)\nCPU: AMD Ryzen Z1 Extreme | AVX-512\nRAM: 11.7 GB (page file 4 GB)\nGPU (used): AMD Radeon Graphics (AMD proprietary driver), driver 26.20.15.14 (LLPC)\nbackend: Vulkan\n`;
const log = `[  10.000] Frontend <Info> yuzu/main_window.cpp:2433:BootGame: Booting game: 0100F2C0115B6000 | The Legend of Zelda: Tears of the Kingdom (64-bit) | 1.2.1
[  20.000] Kernel <Error> core/hle/kernel/k_x.cpp:12:Foo: ReportUnmappedRead C:\\Users\\bob\\secret
[ 910.000] Frontend <Info> core/perf_stats.cpp:204:LogRunSummary: Run summary: 26000 frames in 890 s, average 29.2 fps, 1% low 18.4 fps, 0.1% low 9.9 fps, longest frame 410.0 ms, 12 frames over 100 ms
[ 911.000] Frontend <Info> yuzu/main_window.cpp:2657:OnEmulationStopped: Emulation cleanup completed
[ 920.000] Frontend <Info> yuzu/main_window.cpp:2433:BootGame: Booting game: 01006A800016E000 | Super Smash Bros. Ultimate (64-bit) | 13.0.3
[ 990.000] Frontend <Info> core/perf_stats.cpp:204:LogRunSummary: Run summary: 3900 frames in 65 s, average 60.0 fps, 1% low 55.1 fps, 0.1% low 40.2 fps, longest frame 30.0 ms, 0 frames over 100 ms
`;
function upload(bytes, fields = {}) {
  const form = new FormData();
  form.append("payload_json", JSON.stringify({ content: "test" }));
  for (const [k, v] of Object.entries(fields)) form.append(k, v);
  form.append("files[0]", new Blob([bytes], { type: "application/zip" }), "Dekubi-Log-2026-12-07-100000.zip");
  const encoded = new Request("http://x", { method: "POST", body: form }); // gives the body a length, like a real client
  return encoded.arrayBuffer().then((body) => call("/", { method: "POST", body, headers: {
    "content-type": encoded.headers.get("content-type"), "content-length": String(body.byteLength), "cf-connecting-ip": "203.0.113.7" } }));
}
const json = async (path) => (await call(path)).json();

// 1. Private upload (no public yes): Discord + private copy, no public row.
assert.equal((await upload(zip({ "system-info.txt": info, "log-this-session.txt": log }))).status, 200);
assert.equal(discord, 1);
assert.equal((await json("/api/games")).length, 0);
assert.ok([...kv.keys()].some((k) => k.startsWith("log:")) && kv.has("diag:0100F2C0115B6000"));

// 2. Public upload with the app's dekubi_summary: both games of the log become rows.
const appSummary = { titleId: "0100F2C0115B6000", gameTitle: "The Legend of Zelda: Tears of the Kingdom", build: "v3.0.4",
  platform: "windows", gpu: "AMD Radeon Graphics", frames: 26000, seconds: 890, avg: 29.2, low1: 18.4, low01: 9.9,
  longestMs: 410, over100: 12 };
assert.equal((await upload(zip({ "system-info.txt": info, "log-this-session.txt": log }),
  { dekubi_public: "1", dekubi_summary: JSON.stringify(appSummary) })).status, 200);
const games = await json("/api/games");
assert.deepEqual(games.map((g) => g.title).sort(), ["Super Smash Bros. Ultimate", "The Legend of Zelda: Tears of the Kingdom"]);
const smash = (await json("/api/reports?game=01006A800016E000"))[0];
assert.equal(smash.avg, 60); assert.equal(smash.cpu, "AMD Ryzen Z1 Extreme"); assert.equal(smash.tier, "ally");
assert.equal(smash.gameVersion, "13.0.3"); assert.equal(smash.sessionSeconds, 70);
const stored = JSON.stringify(await json("/api/reports"));
assert.ok(!/bob|secret|203\.0\.113/.test(stored), "no user names, paths or IPs in public rows");

// 3. Website POST: valid one stored, HTML / bad numbers / wrong origin refused.
const post = (body, origin = "https://dekubi.github.io") => call("/api/reports", { method: "POST",
  headers: { origin, "content-type": "application/json", "cf-connecting-ip": "198.51.100.9" }, body: JSON.stringify(body) });
const web = { gameTitle: "Metroid Prime Remastered", build: "v3.0.3", gpu: "AMD Radeon 780M", platform: "rog-ally", tier: "ally", avg: 58.2 };
assert.equal((await post(web)).status, 201);
assert.equal((await post({ ...web, gameTitle: "<script>x</script>" })).status, 400);
assert.equal((await post({ ...web, avg: 5000 })).status, 400);
assert.equal((await post(web, "https://evil.example")).status, 403);
assert.ok((await json("/api/games")).some((g) => g.gameId === "name-metroid-prime-remastered"));
assert.equal((await call("/api/reports?game=x'--")).status, 400);

// 4. Optional: a real log zip from disk goes through the zip parser.
if (process.argv[2]) {
  await upload(readFileSync(process.argv[2]), { dekubi_public: "1" });
  console.log("real zip ->", (await json("/api/games")).map((g) => `${g.title}: ${g.reports}`).join("; "));
}
console.log("relay self-check passed");
