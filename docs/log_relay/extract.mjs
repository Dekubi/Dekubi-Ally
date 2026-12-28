// Dekubi Ally Project: whitelisted performance fields from a Dekubi log export (system-info.txt +
// log-this-session.txt). Shared by worker.js (shared logs) and backfill.mjs (logs on disk).
// Nothing from a log is kept as free text: every field matches a strict pattern (charset +
// length) or is a number in a range. No paths, user names, IPs or raw log lines are kept.

const SAFE_TEXT = /^[A-Za-z0-9 ._+\-\/,:'&]{1,90}$/; // no < > " ` [ ] ( ) \ or control chars

export function safeText(value, max = 90) {
  const v = String(value ?? "").replace(/[()]/g, " ").replace(/\s+/g, " ").trim().slice(0, max).trim();
  return SAFE_TEXT.test(v) ? v : "";
}

export function num(value, min, max) {
  if (value === null || value === undefined || value === "") return null;
  const n = Number(value);
  return Number.isFinite(n) && n >= min && n <= max ? n : null;
}

const SETTING_KEYS = ["backend", "scaling_filter", "resolution_setup", "use_docked_mode", "oot_30fps",
  "gpu_accuracy", "anti_aliasing", "memory_layout_mode"];
export const TIERS = ["deck", "ally", "low", "mid", "high", "pc"];
const MAX_GAMES = 4; // per upload

// Device tier: DEKUBI_DEVICE_TIER when the export lists it; else a guess from the hardware
// (same order as src/yuzu/device_tier.cpp; "pc" when VRAM would be needed to tell mid from high).
function guessTier(info) {
  const hw = `${info.cpu || ""} ${info.gpu || ""}`;
  if (/VANGOGH|Custom GPU 0405|Steam Deck|AMD Custom APU/i.test(hw)) return "deck";
  if (/\bZ[12]\b|Z1 Extreme|Z2 (?:Go|Extreme)|Core Ultra 7 155H|Claw/i.test(hw)) return "ally";
  if (info.ram !== null && info.ram !== undefined && info.ram <= 9) return "low";
  return "pc";
}

export class LogExtractor {
  constructor() {
    this.info = { settings: {} };
    this.sessions = [];
    this.current = null;
    this.lastTime = null;
  }

  infoLine(line) {
    const info = this.info;
    let m;
    line = line.replace(/\r$/, "");
    if ((m = /^Version: Dekubi v(\d{1,2}(?:\.\d{1,3}){0,2})(?: beta)?(?: \| [A-Za-z0-9_.-]{1,48})?$/.exec(line))) {
      info.build = "v" + m[1];
    } else if ((m = /^Dekubi log export, made (\d{4}-\d\d-\d\d) (\d\d:\d\d)$/.exec(line))) {
      info.madeAt = `${m[1]}T${m[2]}:00Z`;
    } else if ((m = /^GPU \(used\): (.{1,120}?)(?: \([A-Za-z ]{1,24}\))?, driver (.{1,60})$/.exec(line))) {
      info.gpu = safeText(m[1]);
      info.driver = safeText(m[2], 40);
    } else if ((m = /^CPU: (.{1,80}?)(?: \| [A-Z0-9-]{2,10})?$/.exec(line))) info.cpu = safeText(m[1], 70);
    else if ((m = /^RAM: (\d{1,3}(?:\.\d)?) GB/.exec(line))) info.ram = num(m[1], 1, 512);
    else if ((m = /^OS: (.{1,80})$/.exec(line))) {
      const os = safeText(m[1], 60);
      info.os = os === "PC" ? "" : os; // the name scrubber turns some Linux names into "PC"
    } else if ((m = /^DEKUBI_DEVICE_TIER=([a-z]{2,5})$/.exec(line)) && TIERS.includes(m[1])) info.tier = m[1];
    else if ((m = /^([a-z0-9_]{1,32}): ([A-Za-z0-9_.]{1,24})$/.exec(line)) && SETTING_KEYS.includes(m[1])) {
      info.settings[m[1]] = m[2];
    }
  }

  logLine(line) {
    let m;
    const t = /^\[\s*(\d{1,7}\.\d{1,6})\]/.exec(line);
    if (t) this.lastTime = Number(t[1]);
    if ((m = /Booting game: ([0-9A-F]{16}) \| (.{1,100}?) \((?:64|32)-bit\)(?: \| (v?[0-9][0-9A-Za-z.]{0,15}))?/.exec(line))) {
      this.endSession();
      const title = safeText(m[2], 80);
      if (!title) return;
      this.current = {
        titleId: m[1], gameTitle: title, gameVersion: m[3] ? safeText(m[3], 16) : "",
        start: this.lastTime, run: null, clean: false,
      };
      return;
    }
    const s = this.current;
    if (!s) return;
    if (!s.gameVersion && (m = /Display version (v?[0-9][0-9A-Za-z.]{0,15}) /.exec(line))) {
      s.gameVersion = safeText(m[1], 16);
    } else if ((m = /Run summary: (\d{1,9}) frames in (\d{1,7}) s, average ([\d.]{1,6}) fps, 1% low ([\d.]{1,6}) fps, 0\.1% low ([\d.]{1,6}) fps, longest frame ([\d.]{1,9}) ms, (\d{1,7}) frames over 100 ms/.exec(line))) {
      s.run = {
        frames: num(m[1], 1, 1e9), runSeconds: num(m[2], 1, 1e7), avg: num(m[3], 0, 1000),
        low1: num(m[4], 0, 1000), low01: num(m[5], 0, 1000), longestMs: num(m[6], 0, 1e7),
        over100: num(m[7], 0, 1e7),
      };
      if (Object.values(s.run).some((v) => v === null)) s.run = null;
    } else if (/OnEmulationStopped: Emulation cleanup completed|OnShutdownBegin: Shutdown requested/.test(line)) {
      s.clean = true;
    }
  }

  endSession() {
    const s = this.current;
    if (!s) return;
    this.current = null;
    s.end = this.lastTime;
    this.sessions.push(s);
  }

  // One report per game session in this log (the last MAX_GAMES); [] when the export is not a
  // Dekubi one or names no GPU.
  results() {
    this.endSession();
    const info = this.info;
    if (!info.build || !info.gpu) return [];
    const driverAndOs = `${info.driver || ""} ${info.os || ""}`;
    const platform = /windows/i.test(driverAndOs) ? "windows"
                   : /mesa|radv|linux|steamos|bazzite/i.test(driverAndOs) ? "linux" : "unknown";
    return this.sessions.slice(-MAX_GAMES).map((s) => {
      const run = s.run && s.run.runSeconds >= 30 ? s.run : null; // shorter runs say nothing
      const length = s.start !== null && s.end !== null ? Math.round(s.end - s.start) : null;
      return {
        titleId: s.titleId,
        gameTitle: s.gameTitle,
        gameVersion: s.gameVersion || "",
        build: info.build,
        os: info.os || "",
        platform,
        cpu: info.cpu || "",
        gpu: info.gpu,
        driver: info.driver || "",
        ramGb: info.ram ?? null,
        tier: info.tier || guessTier(info),
        avg: run ? run.avg : null,
        low1: run ? run.low1 : null,
        low01: run ? run.low01 : null,
        frames: run ? run.frames : null,
        runSeconds: run ? run.runSeconds : null,
        longestMs: run ? run.longestMs : null,
        over100: run ? run.over100 : null,
        sessionSeconds: num(length, 0, 1e7),
        clean: s.clean,
        settings: { ...info.settings },
        madeAt: info.madeAt || null,
      };
    });
  }
}

// Same report seen twice (a re-upload, the same log on disk twice): same key.
export async function dedupeKey(r) {
  const parts = [r.titleId, r.build, r.cpu, r.gpu, r.frames, r.avg, r.longestMs, r.sessionSeconds, r.clean];
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(parts.join("|")));
  return [...new Uint8Array(digest)].slice(0, 12).map((b) => b.toString(16).padStart(2, "0")).join("");
}

export function extractText(systemInfo, sessionLog) {
  const x = new LogExtractor();
  for (const line of String(systemInfo).split("\n")) x.infoLine(line);
  for (const line of String(sessionLog).split("\n")) x.logLine(line);
  return x.results();
}
