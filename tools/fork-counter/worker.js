// SquachWatches in the Wild, for this fork's flasher
// (retrodroid32.github.io/SquachWatch-CYD). Upstream's counter
// (tools/install-counter) only takes installs from squachwatch.com, so the
// fork keeps its own: the same Cloudflare Worker, cut down. Setup in README.md
// next to this file.
//
// One D1 database bound as DB. The flasher sends one POST /hit when an install
// finishes, naming the board; GET / returns the total and the per-board tally.
// It keeps numbers and nothing else: no address, no browser, no time, no
// cookie. Board names are checked against the list below.

const BASE = 0;   // counting starts here
const BOARDS = new Set([
  // The release builds (manifest-<id>.json) ...
  "cyd", "cyd-ili9341", "cyd32-st7798",
  "cyd-std-next", "cyd-ili9341-next", "cyd32-st7798-next",   // v1.24.1 on: the updater layout
  "freenove-s3-40mhz", "freenove-s3-35", "freenove-s3-35-40", "tdeck-plus",
  // ... and the ids the ?lab=1 test builds install under (manifest-lab-<id>.json).
  "freenove-s3", "freenove35-st77922",
]);
const ORIGINS = new Set(["https://retrodroid32.github.io"]);

// One copy of the tally at the edge for a minute: a busy minute costs one
// database read, not one per visit.
const CACHE_SECONDS = 60;

function cors(origin) {
  return {
    "Access-Control-Allow-Origin": ORIGINS.has(origin) ? origin : "https://retrodroid32.github.io",
    "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type",
    "Vary": "Origin",
  };
}

function json(body, origin, extra) {
  return new Response(JSON.stringify(body), {
    headers: { "Content-Type": "application/json", ...cors(origin), ...(extra || {}) },
  });
}

let ready = false;
async function ensureReady(env) {
  if (ready) return;
  await env.DB.prepare(
    "CREATE TABLE IF NOT EXISTS counts (board TEXT PRIMARY KEY, n INTEGER NOT NULL DEFAULT 0)"
  ).run();
  ready = true;
}

async function tally(env) {
  const { results } = await env.DB.prepare("SELECT board, n FROM counts").all();
  let total = BASE;
  const boards = {};
  for (const r of results || []) { total += r.n; boards[r.board] = r.n; }
  return { total, boards };
}

export default {
  async fetch(request, env, ctx) {
    const origin = request.headers.get("Origin") || "";
    const url = new URL(request.url);
    const cacheKey = url.origin + "/__tally";

    if (request.method === "OPTIONS") return new Response(null, { headers: cors(origin) });

    if (request.method === "GET" && url.pathname === "/") {
      const cache = caches.default;
      const hit = await cache.match(cacheKey);
      let body;
      if (hit) {
        body = await hit.json();
      } else {
        await ensureReady(env);
        body = await tally(env);
        ctx.waitUntil(cache.put(cacheKey, new Response(JSON.stringify(body), {
          headers: { "Content-Type": "application/json", "Cache-Control": "public, max-age=" + CACHE_SECONDS },
        })));
      }
      return json(body, origin, { "Cache-Control": "public, max-age=" + CACHE_SECONDS });
    }

    if (request.method === "POST" && url.pathname === "/hit") {
      // Only the flasher page counts; a browser always sends its Origin on a POST.
      if (!ORIGINS.has(origin)) return new Response("no", { status: 403 });
      let board = "";
      try { board = String((await request.json()).board || ""); } catch (e) {}
      if (!BOARDS.has(board)) return new Response("unknown board", { status: 400, headers: cors(origin) });
      await ensureReady(env);
      await env.DB.prepare(
        "INSERT INTO counts (board, n) VALUES (?, 1) ON CONFLICT(board) DO UPDATE SET n = n + 1"
      ).bind(board).run();
      const body = await tally(env);
      ctx.waitUntil(caches.default.delete(cacheKey));   // the installer sees their own count at once
      return json(body, origin);
    }

    return new Response("SquachWatches in the Wild", { status: 404, headers: cors(origin) });
  },
};
