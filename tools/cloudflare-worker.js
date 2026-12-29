// Pinkman Downloads relay (Cloudflare Worker, free plan).
// The Xbox 360 cannot talk to GitHub (HTTPS only). This worker fetches your files from GitHub
// and hands them to the console over plain http://.
//
//   http://<your-worker>.workers.dev/catalog.txt          -> catalog.txt in your repo
//   http://<your-worker>.workers.dev/files/BlueDream.zip  -> files/BlueDream.zip in your repo
//   http://<your-worker>.workers.dev/release/v1.0/Big.zip -> a file attached to a GitHub Release (for files over 100 MB)
//                                                            catalog and files come from the "live" branch the publish action
//                                                            writes, or from BRANCH when there is none. Half-finished downloads
//                                                            can be resumed, and there is a second source if GitHub is busy.
//   http://<your-worker>.workers.dev/cover/4D5307E6       -> a game cover for that Title ID (PinkmanLauncher asks for these
//                                                            when XboxUnity is down or has nothing). Looks in this order:
//                                                              1. covers/<TitleID>.jpg or .png in your repo (your own picks)
//                                                              2. XboxUnity
//                                                              3. Microsoft's marketplace box art (https, which the 360 can't reach)
//                                                            Answers are cached by Cloudflare for a week.
//   http://<your-worker>.workers.dev/about/4D5307E6       -> the game's summary (about/<TitleID>.xml in your repo, else the
//                                                            public Xbox marketplace archive on GitHub), used when Microsoft's
//                                                            catalog does not answer
//
// Change these three lines to match your GitHub repo:
const OWNER = "JessePinkmanXbG";
const REPO = "Pinkman-Downloads";
const BRANCH = "main";
const LIVE = "live";

const COVER_TTL = 7 * 24 * 3600;

function picType(buf) {
  const b = new Uint8Array(buf, 0, Math.min(4, buf.byteLength));
  if (b[0] === 0x89 && b[1] === 0x50 && b[2] === 0x4e && b[3] === 0x47) return "image/png";
  if (b[0] === 0xff && b[1] === 0xd8) return "image/jpeg";
  return null;
}

async function getPicture(src) {
  try {
    const r = await fetch(src, { redirect: "follow", headers: { "User-Agent": "PinkmanLauncher-relay" } });
    if (!r.ok) return null;
    const buf = await r.arrayBuffer();
    const type = buf.byteLength >= 512 ? picType(buf) : null;
    return type ? { buf, type } : null;
  } catch (e) {
    return null;
  }
}

async function fromUnity(tid) {
  // Same api Aurora's asset tools use; the Worker can follow https, so redirects are fine here
  const key = (o, k) => { for (const n in o) if (n.toLowerCase() === k) return o[n]; return undefined; };
  try {
    const r = await fetch(`https://xboxunity.net/api/Covers/${tid}`, { redirect: "follow" });
    if (r.ok) {
      const j = await r.json();
      const list = Array.isArray(j) ? j : (key(j, "items") || key(j, "covers") || []);
      const sorted = list.filter(Boolean).map(c => ({ c,
        s: ((key(c, "official") == 1 || key(c, "official") === true) ? 100000 : 0) + (parseInt(key(c, "rating"), 10) || 0) }))
        .sort((x, y) => y.s - x.s);
      for (const { c } of sorted.slice(0, 3)) {
        for (const f of ["url", "front", "thumbnail"]) {
          const u = key(c, f);
          if (typeof u === "string" && /^(https?:)?\/\//i.test(u)) {
            const pic = await getPicture(u.startsWith("//") ? "https:" + u : u);
            if (pic) return pic;
          }
        }
      }
    }
  } catch (e) { /* fall through to the older route */ }
  try {
    const r = await fetch(`https://xboxunity.net/Resources/Lib/CoverInfo.php?titleid=${tid}`, { redirect: "follow" });
    if (!r.ok) return null;
    const j = await r.json();
    const list = Array.isArray(j) ? j : (key(j, "covers") || []);
    let best = null, bestScore = -1;
    for (const c of list) {
      const id = c && key(c, "coverid");
      if (!id) continue;
      const score = (key(c, "official") == 1 || key(c, "official") === true ? 100 : 0) + (parseInt(key(c, "rating"), 10) || 0);
      if (score > bestScore) { bestScore = score; best = id; }
    }
    return best ? await getPicture(`https://xboxunity.net/Resources/Lib/Cover.php?cid=${best}&size=large`) : null;
  } catch (e) {
    return null;   // down, or not JSON
  }
}

async function cover(tid, request, ctx) {
  const cache = caches.default;
  const key = new Request(new URL(`/cover/${tid}`, request.url).toString());
  const hit = await cache.match(key);
  if (hit) return hit;

  const pic =
    (await getPicture(`https://raw.githubusercontent.com/${OWNER}/${REPO}/${BRANCH}/covers/${tid}.jpg`)) ||
    (await getPicture(`https://raw.githubusercontent.com/${OWNER}/${REPO}/${BRANCH}/covers/${tid}.png`)) ||
    (await fromUnity(tid)) ||
    (await getPicture(`https://download-ssl.xbox.com/content/images/66acd000-77fe-1000-9115-d802${tid.toLowerCase()}/1033/boxartlg.jpg`));

  let res;
  if (pic) {
    res = new Response(pic.buf, { status: 200, headers: {
      "Content-Type": pic.type, "Content-Length": String(pic.buf.byteLength), "Cache-Control": `public, max-age=${COVER_TTL}` } });
  } else {
    // "no cover" is only remembered for a day, so a cover you add to the repo shows up soon
    res = new Response("no cover\n", { status: 404, headers: { "Content-Type": "text/plain", "Cache-Control": "public, max-age=86400" } });
  }
  ctx.waitUntil(cache.put(key, res.clone()));
  return res;
}

async function about(tid) {
  const t = tid.toLowerCase();
  for (const src of [`https://raw.githubusercontent.com/${OWNER}/${REPO}/${BRANCH}/about/${tid}.xml`,
                     `https://raw.githubusercontent.com/jamesruddick/xbox-live-marketplace-archive/main/xbox-live-marketplace.en-us/66acd000-77fe-1000-9115-d802${t}.xml`]) {
    const r = await fetch(src, { cf: { cacheTtl: COVER_TTL, cacheEverything: true } });
    if (r.ok) return new Response(await r.text(), { headers: { "Content-Type": "text/xml; charset=utf-8", "Cache-Control": "public, max-age=86400" } });
    if (r.status !== 404) return new Response("try again\n", { status: 502 });
  }
  return new Response("no summary\n", { status: 404 });
}

// Every place a file can come from, best first.
function sources(path) {
  const enc = path.split("/").map(encodeURIComponent).join("/");
  if (path.startsWith("release/")) return [`https://github.com/${OWNER}/${REPO}/releases/download/${enc.slice(8)}`];
  const raw = b => `https://raw.githubusercontent.com/${OWNER}/${REPO}/${b}/${enc}`;
  const cdn = b => `https://cdn.jsdelivr.net/gh/${OWNER}/${REPO}@${b}/${enc}`;
  return [raw(LIVE), raw(BRANCH), cdn(LIVE)];
}

async function file(path, request) {
  const range = request.headers.get("Range");
  const isText = path.endsWith(".txt");
  const named = /^(files|release\/live-files)\/[0-9a-f]{8}-/.test(path);          // the checksum is in the name: never changes
  const list = sources(path);
  for (let round = 0; round < 3; round++) {
    let failed = false;                                                            // "not found" is only said when GitHub really said so
    if (round) await new Promise(ok => setTimeout(ok, 400 * round));
    for (const src of list) {
      if (src.includes("jsdelivr") && !(named && failed)) continue;                // only when GitHub is busy; it can be hours behind for a file that changes
      if (src.includes(`/${BRANCH}/`) && failed) continue;                         // the live branch comes first, wait for its answer
      const h = { "User-Agent": "PinkmanLauncher-relay", "Accept-Encoding": "identity" };
      if (range) h.Range = range;
      let r;
      try { r = await fetch(src, { redirect: "follow", headers: h, cf: { cacheEverything: named, cacheTtlByStatus: { "200-299": named ? 604800 : 30, "300-599": 0 } } }); }
      catch (e) { failed = true; continue; }
      if (r.status === 416) return new Response("", { status: 416 });
      if (r.status === 404) { if (r.body) await r.body.cancel(); continue; }
      if (r.status !== 200 && r.status !== 206) { failed = true; if (r.body) await r.body.cancel(); continue; }
      const out = new Headers({ "Cache-Control": "no-cache, no-transform", "Accept-Ranges": "bytes",
        "Content-Type": isText ? "text/plain; charset=utf-8" : "application/octet-stream" });
      if (isText && r.status === 200) return new Response(await r.arrayBuffer(), { status: 200, headers: out });
      const cr = r.headers.get("Content-Range");
      if (cr) out.set("Content-Range", cr);
      const len = r.headers.get("Content-Length");
      let body = r.body;
      if (len && !r.headers.get("Content-Encoding") && request.method === "GET" && typeof FixedLengthStream !== "undefined") {
        const pipe = new FixedLengthStream(Number(len));                           // keeps the size, so the console can show progress
        r.body.pipeTo(pipe.writable).catch(() => {});
        body = pipe.readable;
      }
      return new Response(request.method === "HEAD" ? null : body, { status: r.status, headers: out });
    }
    if (!failed) return new Response(`not found: ${path}\n`, { status: 404 });
  }
  return new Response("GitHub did not answer, try again\n", { status: 502 });
}

export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url);
    const cm = url.pathname.match(/^\/cover\/([0-9A-Fa-f]{8})\/?$/);
    if (cm) return cover(cm[1].toUpperCase(), request, ctx);
    const am = url.pathname.match(/^\/about\/([0-9A-Fa-f]{8})\/?$/);
    if (am) return about(am[1].toUpperCase());
    if (request.method !== "GET" && request.method !== "HEAD") return new Response("no\n", { status: 405 });
    let path;
    try { path = decodeURIComponent(url.pathname.replace(/^\/+/, "")); } catch (e) { return new Response("bad path\n", { status: 400 }); }
    if (path === "") path = "catalog.txt";
    if (path.includes("..")) return new Response("bad path\n", { status: 400 });
    return file(path, request);
  },
};
