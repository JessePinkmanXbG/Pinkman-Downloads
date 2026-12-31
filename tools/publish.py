#!/usr/bin/env python3
"""Turns files/ (and the zips attached to Releases) into the list the PinkmanLauncher Downloads blade shows.

GitHub runs this by itself after every change. It repacks each item into a clean zip, checks it, and puts catalog.txt plus the
files on the "live" branch in one step, so consoles see either the old list or the new one, never something in between.
A file with a problem is left out and explained in the run's summary; everything else is still published.

Try it on a PC without publishing:  python tools/publish.py --test out_folder
"""
import datetime, io, json, os, re, shutil, subprocess, sys, tempfile, time, zipfile, zlib

BIG_RELEASE = "live-files"            # finished zips too big for a branch are attached to this release
BRANCH_LIMIT = 95 * 1024 * 1024       # GitHub refuses files over 100 MB in a branch
STORE_OVER = 90 * 1024 * 1024         # the launcher unpacks compressed files in memory, so bigger ones go in uncompressed
MAX_ZIP = 2 * 1000 ** 3 - 1           # limit of a release attachment, and of a normal zip on the console
ARCHIVES = (".zip", ".rar", ".7z")
JUNK = re.compile(r"(^|/)(__MACOSX|\.git|\.svn|\.DS_Store|Thumbs\.db|desktop\.ini|\._[^/]*)(/|$)", re.I)
# things that belong to one console or person and must never go public, and disc images
PRIVATE = re.compile(r"(^|/)(kv(_dec|_enc)?\.bin|key_?vault[^/]*|cpu_?key[^/]*|[^/]*fuse_?sets?[^/]*|fuses?\.txt|secdata\.bin|"
                     r"(flash|nand)_?(dmp|dump)[^/]*|nand[^/]*\.bin|id_rsa[^/]*|[^/]*\.(ppk|kdbx))$", re.I)
DISC = re.compile(r"\.(iso|xiso|cso|gcm|wbfs|god)$", re.I)
SINGULAR = {"apps": "app", "plugins": "plugin", "tools": "tool", "homebrew": "game", "games": "game", "emulators": "app", "dashboards": "app"}

class Problem(Exception):
    pass

def run(*a, check=True, **k):
    r = subprocess.run(a, capture_output=True, text=True, **k)
    if check and r.returncode:
        raise RuntimeError(f"{a[0]} {a[1] if len(a) > 1 else ''} failed: {r.stderr.strip()[-600:]}")
    return r

def retry(fn, what):
    for n in range(5):
        try:
            return fn()
        except Exception as e:
            if n == 4: raise
            print(f"  {what}: {e}; trying again")
            time.sleep(0 if os.environ.get("FAST") else 5 * (n + 1))

def clean(s):
    return re.sub(r"\s+", " ", s.replace("|", "-").replace("#", "").encode("ascii", "replace").decode().replace("?", "")).strip()

def split_name(stem):
    """'BlueDream v1.2' -> ('BlueDream', '1.2'). A plain number needs a dot or a v, so 'Spelunkr360' and 'Doom 3' stay whole."""
    m = re.match(r"^(.+?)[ ._-]+(?:v\.?|version[ ._]?)?(\d+(?:\.\d+)+[a-z]?\d*)$", stem, re.I) or re.match(r"^(.+?)[ ._-]+v(\d+[a-z]?)$", stem, re.I)
    name, ver = (m.group(1), m.group(2)) if m else (stem, "")
    if " " not in name:
        name = name.replace("_", " ")
        if name.count(".") and not re.search(r"\d\.\d", name): name = name.replace(".", " ")      # GitHub turns spaces in attachments into dots
    return clean(name.strip(" ._-")), ver

def read_items(path):
    items, cur = {}, None
    if not os.path.exists(path): return items
    for ln in open(path, encoding="utf-8-sig", errors="replace"):
        ln = ln.strip()
        if not ln or ln[0] in "#;": continue
        if ln[0] == "[" and ln[-1] == "]":
            cur = items.setdefault(ln[1:-1].strip().lower(), {"_used": False})
        elif "=" in ln and cur is not None:
            k, v = ln.split("=", 1)
            cur[k.strip().lower()] = v.strip()
    return items

def human(n):
    return f"{n / 1024 ** 3:.1f} GB" if n >= 1024 ** 3 else f"{n / 1024 ** 2:.1f} MB" if n >= 1024 ** 2 else f"{max(1, round(n / 1024))} KB"

def unpack(src, tmp):
    """Everything in an archive, a folder or a single file, as {path inside: real file}."""
    out = {}
    if os.path.isdir(src): root = src
    elif src.lower().endswith(ARCHIVES):
        root = tempfile.mkdtemp(dir=tmp)
        if src.lower().endswith(".zip"):
            try:
                with zipfile.ZipFile(src) as z:
                    for i in z.infolist():
                        n = i.filename.replace("\\", "/")
                        if i.flag_bits & 1: raise Problem("it has a password")
                        if n.startswith("/") or ":" in n or ".." in n.split("/"): raise Problem(f"unsafe path inside: {n}")
                        if n.endswith("/") or JUNK.search(n): continue
                        t = os.path.join(root, *n.split("/"))
                        os.makedirs(os.path.dirname(t), exist_ok=True)
                        with z.open(i) as a, open(t, "wb") as b: shutil.copyfileobj(a, b, 1 << 20)      # checks the CRC too
            except Problem: raise
            except Exception as e: raise Problem(f"the zip is damaged or uses an unusual format ({e})")
        else:
            exe = shutil.which("7z") or shutil.which("7zz")
            if not exe: raise Problem("cannot open this kind of archive here, use a .zip")
            r = run(exe, "x", "-y", "-p", "-o" + root, src, check=False)
            if r.returncode: raise Problem("cannot open the archive (password, damaged?), use a .zip")
    else:
        return {os.path.basename(src): src}
    for d, _, fs in os.walk(root):
        for f in fs:
            p = os.path.join(d, f)
            if os.path.islink(p): raise Problem("it contains links")
            n = os.path.relpath(p, root).replace(os.sep, "/")
            if not JUNK.search(n): out[n] = p
    return out

def strip_top(files):
    """'BlueDream/default.xex' -> 'default.xex' when everything sits in one folder."""
    for _ in range(3):
        tops = {n.split("/")[0] for n in files}
        if len(tops) != 1 or any("/" not in n for n in files): break
        if next(iter(tops)).lower() in ("content", "media", "$systemupdate"): break
        files = {n.split("/", 1)[1]: p for n, p in files.items()}
    return files

def check(files, dest):
    if not files: raise Problem("it is empty")
    seen = {}
    for n, p in sorted(files.items()):
        if PRIVATE.search(n): raise Problem(f"'{n}' looks like private console data (keyvault, CPU key or NAND). Take it out")
        if n.lower().endswith((".pem", ".key")) and b"PRIVATE KEY" in open(p, "rb").read(): raise Problem(f"'{n}' holds a private key. Take it out")
        if DISC.search(n): raise Problem(f"'{n}' is a disc image")
        if n.lower() in seen: raise Problem(f"'{n}' is in it twice, once as '{seen[n.lower()]}'")
        seen[n.lower()] = n
        for part in n.split("/"):
            if len(part) > 42: raise Problem(f"'{part}' is {len(part)} characters long, the Xbox allows 42")
            if re.search(r'[<>=?:;"*+,\\|]|[^\x20-\x7e]', part) or part.endswith((" ", ".")): raise Problem(f"'{part}' has a character the Xbox does not allow in file names")
        if len(dest) + 1 + len(n) > 240: raise Problem(f"the path of '{n}' is too long for the Xbox")
        if os.path.getsize(p) >= 2 ** 32 - 1: raise Problem(f"'{n}' is over 4 GB")

def pack(files, dst):
    """A plain zip, always the same bytes for the same content."""
    with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED, allowZip64=False) as z:
        for n in sorted(files, key=str.lower):
            i = zipfile.ZipInfo(n, (2020, 1, 1, 0, 0, 0))
            size = os.path.getsize(files[n])
            i.compress_type = zipfile.ZIP_STORED if size > STORE_OVER else zipfile.ZIP_DEFLATED
            i.file_size = size
            with open(files[n], "rb") as a, z.open(i, "w") as b: shutil.copyfileobj(a, b, 1 << 20)

def crc_of(path):
    c = 0
    with open(path, "rb") as f:
        while b := f.read(1 << 20): c = zlib.crc32(b, c)
    return c

def releases():
    """Attachments of every release except our own: [(tag, file name, size, date, url)]"""
    r = run("gh", "api", "--paginate", f"repos/{os.environ['REPO']}/releases?per_page=100", "--jq", ".[] | {tag_name, draft, name, assets: [.assets[] | {name, size, updated_at}]}")
    return [json.loads(l) for l in r.stdout.splitlines() if l.strip()]

def gather(test, tmp):
    """(kind folder, file name, real path, date)"""
    out = []
    if os.path.isdir("files"):
        for kind in sorted(os.listdir("files")):
            kd = os.path.join("files", kind)
            if not os.path.isdir(kd):
                if not kind.startswith(("_", ".")): out.append(("Apps", kind, kd))
                continue
            out += [(kind, n, os.path.join(kd, n)) for n in sorted(os.listdir(kd)) if not n.startswith(("_", ".")) and n.lower() != "readme.md"]
    # GitHub takes at most 100 MB per file: "Name 1.0.zip.001", ".002" ... are put back together
    whole, parts = [], {}
    for kind, n, p in out:
        m = re.match(r"(.+)\.(\d{3})$", n)
        if m and os.path.isfile(p): parts.setdefault((kind, m.group(1)), []).append((int(m.group(2)), p))
        else: whole.append((kind, n, p, p))
    for (kind, n), l in parts.items():
        l.sort()
        j = os.path.join(tempfile.mkdtemp(dir=tmp), n)
        if [i for i, _ in l] == list(range(1, len(l) + 1)):
            with open(j, "wb") as o:
                for _, p in l:
                    with open(p, "rb") as a: shutil.copyfileobj(a, o, 1 << 20)
        else: open(j, "wb").close()                                   # a part is missing: reported as a damaged zip
        whole.append((kind, n, j, l[0][1]))
    res = []
    for kind, n, p, src in whole:
        d = run("git", "log", "-1", "--format=%cs", "--", src, check=False).stdout.strip() or datetime.date.today().isoformat()
        res.append((kind, n, p, d))
    if not test:
        for rel in retry(releases, "reading the releases"):
            if rel["draft"] or rel["tag_name"] == BIG_RELEASE: continue
            kinds = {k.lower(): k for k in list(os.listdir("files") if os.path.isdir("files") else []) + ["Apps", "Plugins", "Tools", "Homebrew", "Emulators"]}
            kind = next((kinds[t] for t in ((rel["tag_name"] or "").lower(), (rel["name"] or "").lower()) if t in kinds), "Apps")
            for a in rel["assets"]:
                d = tempfile.mkdtemp(dir=tmp)
                print(f"getting {a['name']} from release {rel['tag_name']}")
                retry(lambda: run("gh", "release", "download", rel["tag_name"], "-R", os.environ["REPO"], "-p", a["name"], "-D", d, "--clobber"), a["name"])
                p = os.path.join(d, a["name"])
                if os.path.getsize(p) != a["size"]: raise RuntimeError(f"{a['name']} arrived incomplete")
                res.append((kind, a["name"], p, a["updated_at"][:10]))
    return res

def build(out, test, tmp):
    items, rows, good, bad = read_items("items.txt"), [], [], []
    os.makedirs(out + "/files", exist_ok=True)
    os.makedirs(out + "/big", exist_ok=True)
    used, dests = {}, {}
    for kind, fname, path, date in gather(test, tmp):
        stem = fname if os.path.isdir(path) else os.path.splitext(fname)[0]
        name, ver = split_name(stem)
        o = next((items[k] for k in (fname.lower(), stem.lower(), name.lower()) if k in items), {})
        o["_used"] = True
        if o.get("hide", "").lower() in ("yes", "1", "true"): continue
        name, ver = clean(o.get("name") or name), clean(o.get("version") or ver or date.replace("-", "."))
        try:
            if not name or "=" in name: raise Problem("it needs a proper name")
            folder = re.sub(r'[<>=?:;"*+,/\\|]', "", name)[:42].strip(" .")
            dest = clean(o.get("install") or f"Hdd1:\\{kind}\\{folder}").replace("/", "\\").rstrip("\\")
            if not re.match(r"^(Hdd1|Usb[0-2]):(\\[^:]+)?$", dest) or ".." in dest: raise Problem(f"install folder '{dest}' must look like Hdd1:\\Apps\\Name, or Hdd1: for the root of the drive")
            if any(len(p) > 42 for p in dest.split("\\")): raise Problem("a folder in the install path is over 42 characters")
            if name.lower() in used: raise Problem(f"there is already an item called '{name}' ({used[name.lower()]})")
            files = strip_top(unpack(path, tmp))
            check(files, dest)
            z = os.path.join(tmp, "item.zip")
            try: pack(files, z)
            except (zipfile.LargeZipFile, RuntimeError, OverflowError): raise Problem("it is over 2 GB")
            size, crc = os.path.getsize(z), crc_of(z)
            if size > MAX_ZIP: raise Problem("it is over 2 GB")
            fn = f"{crc:08x}-{re.sub(r'[^A-Za-z0-9._-]+', '_', name)[:60]}.zip"
            big = size > BRANCH_LIMIT
            shutil.move(z, f"{out}/{'big' if big else 'files'}/{fn}")
            url = (f"release/{BIG_RELEASE}/" if big else "files/") + fn
            desc = clean(o.get("description", ""))
            if o.get("author"): desc = (desc + "  " if desc else "") + "by " + clean(o["author"])
            typ = clean(o.get("type") or SINGULAR.get(kind.lower(), "app")).lower()
            rows.append((typ != "plugin", kind.lower(), name.lower(), f"{typ} | {name} | {ver} | {human(size)} | {dest} | {url} | {desc} | {size} | {crc:08x}"))
            used[name.lower()] = fname
            good.append(f"{name} {ver}  ({human(size)}, {len(files)} files, to {dest})")
        except Problem as e:
            bad.append(f"{kind}/{fname}: {e}")
    unused = [k for k, v in items.items() if not v["_used"]]
    rows.sort()                                                      # plugins first, then the rest by folder and name
    with open(out + "/catalog.txt", "w", newline="\n") as f:
        f.write("# PinkmanLauncher downloads, written by tools/publish.py. Do not edit: change files/ or items.txt instead.\n")
        f.writelines(r[3] + "\n" for r in rows)
    return good, bad, unused

def report(good, bad, unused):
    t = f"## {len(good)} items on the Downloader blade\n" + "".join(f"- {g}\n" for g in good)
    if bad: t += "\n## Left out, needs fixing\n" + "".join(f"- **{b}**\n" for b in bad)
    if unused: t += "\n## Entries in items.txt with no matching file\n" + "".join(f"- {u}\n" for u in unused)
    print(t)
    if os.environ.get("GITHUB_STEP_SUMMARY"): open(os.environ["GITHUB_STEP_SUMMARY"], "a").write(t)

def urls(catalog):
    return {f[5].strip() for f in (l.split("|") for l in catalog.splitlines() if l and l[0] != "#") if len(f) > 5}

def publish(out, tmp):
    """Puts out/ on the live branch as one commit. Files of the list before this one stay, for consoles that still show it."""
    live, repo = os.path.join(tmp, "live"), os.environ["REPO"]
    remote = run("git", "remote", "get-url", "origin").stdout.strip()
    run("git", "init", "-q", live)
    g = lambda *a, **k: run("git", "-C", live, *a, **k)
    g("remote", "add", "origin", remote)
    old = ""
    have = retry(lambda: run("git", "ls-remote", "--heads", "origin", "live"), "looking for the live branch").stdout.strip()
    if have:
        retry(lambda: g("fetch", "-q", "--depth", "1", "origin", "live"), "getting the live branch")
        g("checkout", "-q", "-B", "old", "FETCH_HEAD")
        old = open(live + "/catalog.txt").read() if os.path.exists(live + "/catalog.txt") else ""
    new = open(out + "/catalog.txt").read()
    keep = urls(old) | urls(new)
    bigs = [f for f in os.listdir(out + "/big")]
    if bigs or any(u.startswith("release/" + BIG_RELEASE) for u in urls(old)):
        r = run("gh", "release", "view", BIG_RELEASE, "-R", repo, "--json", "assets", check=False)
        if r.returncode:
            retry(lambda: run("gh", "release", "create", BIG_RELEASE, "-R", repo, "--latest=false", "-t", "Files for the Downloader blade",
                              "-n", "Made by the publish action. Do not change anything here."), "making the release for big files")
            there = {}
        else: there = {a["name"]: a["size"] for a in json.loads(r.stdout)["assets"]}
        for f in bigs:
            p = f"{out}/big/{f}"
            if there.get(f) != os.path.getsize(p):
                print("uploading", f)
                retry(lambda: run("gh", "release", "upload", BIG_RELEASE, p, "-R", repo, "--clobber"), f)
    g("checkout", "-q", "--orphan", "fresh")
    os.makedirs(live + "/files", exist_ok=True)
    for f in os.listdir(live + "/files"):
        if "files/" + f not in keep: os.remove(f"{live}/files/{f}")
    for f in os.listdir(out + "/files"): shutil.copy(f"{out}/files/{f}", f"{live}/files/{f}")
    open(live + "/catalog.txt", "w", newline="\n").write(new)
    # nothing goes out unless every entry has its file, with the size and checksum it promises
    for l in new.splitlines():
        if l[:1] in ("#", ""): continue
        c = [x.strip() for x in l.split("|")]
        p = f"{live}/{c[5]}" if c[5].startswith("files/") else f"{out}/big/{c[5].split('/')[-1]}"
        if os.path.getsize(p) != int(c[7]) or f"{crc_of(p):08x}" != c[8]: raise RuntimeError(f"{c[1]} does not match its catalog entry")
    g("add", "-A")
    g("-c", "user.name=pinkman-downloads", "-c", "user.email=actions@users.noreply.github.com", "commit", "-q", "--allow-empty", "-m", "Downloads list")
    retry(lambda: g("push", "-q", "-f", "origin", "HEAD:refs/heads/live"), "publishing")
    if bigs or old:
        r = run("gh", "release", "view", BIG_RELEASE, "-R", repo, "--json", "assets", check=False)
        if r.returncode == 0:
            for a in json.loads(r.stdout)["assets"]:
                if f"release/{BIG_RELEASE}/{a['name']}" not in keep: run("gh", "release", "delete-asset", BIG_RELEASE, a["name"], "-R", repo, "-y", check=False)

def main():
    os.chdir(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    test = len(sys.argv) > 2 and sys.argv[1] == "--test"
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        out = os.path.abspath(sys.argv[2]) if test else os.path.join(tmp, "out")
        good, bad, unused = build(out, test, tmp)
        report(good, bad, unused)
        if not test: publish(out, tmp)
    if bad: sys.exit("Published, but some files were left out: see the list above.")

if __name__ == "__main__":
    main()
