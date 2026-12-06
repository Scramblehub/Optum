#!/usr/bin/env python3
"""optum detect: the software a person uses, from their own computer. On a Chrome-style History file and
a Firefox places.sqlite built here, and a folder of .desktop files: each catalog vendor's visits, days,
last use and time (Chromium's durations, an hour at most per visit), split into the app (its app
hosts) and its website (only visited: "never signed in to the app"); a visit older than the window
left out; sessions split at a 30-minute gap; installed apps matched by name. What must not happen: a
site that isn't a catalog vendor, or any address's path or query, in the output; the temporary copy
left behind; the original file changed. A file that isn't a history file is reported, not a crash.
Then optum discover --detected counts it: the app's use as browser history, one person, active. And
the usual places, in a stand-in home folder: Firefox's newer ~/.config/mozilla/firefox, LibreWolf, and
Zen with its profiles in a Profiles folder, each found and named; an empty home says no history was found.

    check_detect.py OPTUM_BINARY"""
import hashlib
import json
import os
import sqlite3
import subprocess
import sys
import tempfile

OPTUM = sys.argv[1]
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
CATALOG = os.path.join(ROOT, "Core", "catalog", "vendors.json")
fails = []
check = lambda cond, what: cond or fails.append(what)  # noqa: E731

DAY = 86400
AS_OF = "2026-11-30"
END = 1796083199  # 2026-11-30T23:59:59Z


def chrome_us(t):  # microseconds since 1601
    return int((t + 11644473600) * 1e6)


with tempfile.TemporaryDirectory() as d:
    prof = os.path.join(d, "google-chrome", "Default")
    os.makedirs(prof)
    hist = os.path.join(prof, "History")
    db = sqlite3.connect(hist)
    db.executescript("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER, visit_duration INTEGER);")
    urls = {1: "https://app.hubspot.com/contacts/123/record/0-1/987?token=secret-token-123",
            2: "https://www.hubspot.com/pricing",
            3: "https://chatgpt.com/c/abc",
            4: "https://www.salesforce.com/products/",
            5: "https://mybank.example/accounts/42",
            6: "file:///home/someone/notes.txt"}
    db.executemany("INSERT INTO urls VALUES (?, ?)", urls.items())
    t0 = END - 3 * DAY - 12 * 3600  # midday on the 27th
    visits = [(1, t0, 600), (1, t0 + 900, 7200 * 3), (1, t0 + 3 * 3600, 60),  # two sittings; one visit capped at an hour
              (1, t0 - 200 * DAY, 60),                                         # outside the 90-day window
              (2, t0, 30), (4, t0, 30), (4, t0 + 60, 30), (5, t0, 30), (6, t0, 30), (3, END - 10 * DAY, 120)]
    db.executemany("INSERT INTO visits (url, visit_time, visit_duration) VALUES (?, ?, ?)",
                   [(u, chrome_us(t), int(s * 1e6)) for u, t, s in visits])
    db.commit()
    db.close()
    fx = os.path.join(d, "firefox", "abc.default-release")
    os.makedirs(fx)
    places = os.path.join(fx, "places.sqlite")
    db = sqlite3.connect(places)
    db.executescript("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE moz_historyvisits (id INTEGER PRIMARY KEY, place_id INTEGER, visit_date INTEGER);")
    db.execute("INSERT INTO moz_places VALUES (1, 'https://app.slack.com/client/T1/C2')")
    db.executemany("INSERT INTO moz_historyvisits (place_id, visit_date) VALUES (1, ?)", [(int((END - k * DAY) * 1e6),) for k in (1, 2, 5)])
    db.commit()
    db.close()
    apps = os.path.join(d, "applications")
    os.makedirs(apps)
    for name, entry in (("slack.desktop", "Slack"), ("notion.desktop", "Notion Desktop"), ("game.desktop", "Square Puzzle Deluxe"), ("vim.desktop", "Vim")):
        open(os.path.join(apps, name), "w").write(f"[Desktop Entry]\nType=Application\nName={entry}\nExec=x\n")
    bad = os.path.join(d, "broken", "History")
    os.makedirs(os.path.dirname(bad))
    open(bad, "w").write("not a database")
    before = hashlib.sha256(open(hist, "rb").read()).hexdigest()

    tmp = os.path.join(d, "tmp")
    os.makedirs(tmp)
    env = dict(os.environ, TMPDIR=tmp, TMP=tmp, TEMP=tmp)
    out = os.path.join(d, "detected.json")
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--history", hist, "--history", places, "--history", bad, "--apps-dir", apps,
                        "--as-of", AS_OF, "-f", "json", "-o", out], capture_output=True, text=True, env=env)
    check(r.returncode == 0, f"optum detect: {r.stderr[-300:]}")
    text = open(out).read() if r.returncode == 0 else "{}"
    rep = json.loads(text)
    det = {x["vendor"]: x for x in rep.get("detected", [])}

    hb = det.get("HubSpot", {}).get("browser", {})
    check(hb.get("visits") == 3 and hb.get("website_visits") == 1 and hb.get("days") == 1 and hb.get("last_seen") == "2026-11-27",
          f"HubSpot: 3 app visits in the window, 1 to its website: {hb}")
    check(hb.get("seconds") == 600 + 3600 + 60, f"time on it, a visit counting an hour at most: {hb.get('seconds')}")
    check(det.get("HubSpot", {}).get("used") is True, "HubSpot: used")
    sf = det.get("Salesforce", {})
    check(sf.get("used") is False and sf.get("browser", {}).get("website_visits") == 2 and "never signed in" in sf.get("evidence", ""),
          f"Salesforce: only its website, never the app: {sf}")
    oa = det.get("OpenAI", {}).get("browser", {})
    check(oa.get("visits") == 1, f"OpenAI: chatgpt.com is the app: {oa}")
    sl = det.get("Slack", {})
    check(sl.get("browser", {}).get("visits") == 3 and sl["browser"].get("browsers") == ["Firefox"] and "Slack" in sl.get("installed", []),
          f"Slack: Firefox history (no durations) and installed: {sl}")
    check("Notion Desktop" in det.get("Notion", {}).get("installed", []), f"Notion: installed, matched by name: {det.get('Notion')}")
    check("Square" not in det, f"a game named 'Square ...' isn't Square the payments company: {det.get('Square')}")
    sess = [s for s in rep.get("sessions", []) if s["vendor"] == "HubSpot"]
    check(len(sess) == 2 and sess[0]["visits"] == 2, f"HubSpot: two sittings (a 30-minute gap): {sess}")
    check("mybank" not in text and "secret-token" not in text and "/contacts/" not in text and "notes.txt" not in text and "/pricing" not in text,
          "no unknown site, no path or query, no local file in the output")
    check(rep.get("unmatched_visits") == 1, f"the unknown site only counted: {rep.get('unmatched_visits')}")
    srcs = rep.get("sources", [])
    check(any(s.get("browser") == "Chrome" and s.get("matched") == 7 for s in srcs), f"the Chrome file read: {srcs}")
    check(any("error" in s and s.get("profile") == "broken" for s in srcs), f"a file that isn't a history file: reported: {srcs}")
    check(os.listdir(tmp) == [], f"the temporary copies are gone: {os.listdir(tmp)}")

    # Switching: a visit to another tool within five minutes of the last one's end; A, B, A is a back-and-forth.
    # By pair of tools, with the days and the back-and-forth's time; nothing else about the visits.
    sw = os.path.join(d, "switching", "History")
    os.makedirs(os.path.dirname(sw))
    db = sqlite3.connect(sw)
    db.executescript("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER, visit_duration INTEGER);")
    db.executemany("INSERT INTO urls VALUES (?, ?)", [(1, "https://app.hubspot.com/x"), (2, "https://calendly.com/y"), (3, "https://chatgpt.com/c"),
                                                       (4, "https://www.hubspot.com/pricing")])
    t1 = END - 5 * DAY - 10 * 3600
    seq = [(1, t1, 60), (2, t1 + 100, 30), (4, t1 + 150, 10), (1, t1 + 200, 60),  # HubSpot, Calendly, HubSpot: a back-and-forth (its website: not a visit to the app)
           (3, t1 + 2000, 60),                                                    # half an hour later: not a switch
           (2, t1 + 2100, 30)]                                                    # ChatGPT, then Calendly
    db.executemany("INSERT INTO visits (url, visit_time, visit_duration) VALUES (?, ?, ?)", [(u, chrome_us(t), int(x * 1e6)) for u, t, x in seq])
    db.commit()
    db.close()
    out2 = os.path.join(d, "switching.json")
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--history", sw, "--apps-dir", os.path.join(d, "none"), "--as-of", AS_OF, "-f", "json", "-o", out2],
                       capture_output=True, text=True, env=env)
    pairs = {(x["a"], x["b"]): x for x in json.load(open(out2)).get("switches", [])} if r.returncode == 0 else {}
    ch = pairs.get(("Calendly", "HubSpot"), {})
    check(ch.get("switches") == 2 and ch.get("back_and_forth") == 1 and ch.get("back_and_forth_seconds") == 100 and ch.get("days") == 1,
          f"HubSpot and Calendly: two switches, one back-and-forth of 100 seconds (in Calendly, then back): {ch} {r.stderr[-200:]}")
    co = pairs.get(("Calendly", "OpenAI"), {})
    check(co.get("switches") == 1 and co.get("back_and_forth") == 0 and len(pairs) == 2, f"ChatGPT then Calendly: one switch; nothing else: {pairs}")
    check("calendly.com" not in open(out2).read().split('"switches"')[1], "the switches hold tool names, never addresses")
    check(hashlib.sha256(open(hist, "rb").read()).hexdigest() == before, "the original history file is unchanged")

    # A write-ahead log that's there but can't be copied: recent visits would be missing, so it's an error.
    wprof = os.path.join(d, "walbrowser", "Default")
    os.makedirs(wprof)
    whist = os.path.join(wprof, "History")
    import shutil
    shutil.copy(hist, whist)
    wal = whist + "-wal"
    open(wal, "wb").write(b"\0" * 64)
    os.chmod(wal, 0)
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--history", whist, "--no-apps", "--as-of", AS_OF, "-f", "json"], capture_output=True, text=True, env=env)
    os.chmod(wal, 0o600)
    ws = json.loads(r.stdout or "{}")
    wsrc = ws.get("sources", [])
    check(os.geteuid() == 0 or (any("-wal" in s.get("error", "") for s in wsrc) and not ws.get("detected")),
          f"a -wal file that can't be copied: an error, no partial history: {wsrc} {ws.get('detected')}")
    os.remove(wal)

    # A damaged database, readable at first and broken partway through the visits: an error, not the rows before it.
    big = os.path.join(d, "bigbrowser", "Default", "History")
    os.makedirs(os.path.dirname(big))
    db = sqlite3.connect(big)
    db.executescript("PRAGMA page_size=1024; CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time INTEGER, visit_duration INTEGER);")
    db.execute("INSERT INTO urls VALUES (1, 'https://app.hubspot.com/x')")
    db.executemany("INSERT INTO visits (url, visit_time, visit_duration) VALUES (1, ?, 1000000)", [(chrome_us(END - DAY - k),) for k in range(5000)])
    db.commit()
    db.close()
    raw = bytearray(open(big, "rb").read())
    for off in range(len(raw) * 2 // 3, len(raw), 1024):  # wreck the later pages of the visits table
        raw[off:off + 1024] = b"\xff" * 1024
    open(big, "wb").write(raw)
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--history", big, "--no-apps", "--as-of", AS_OF, "-f", "json"], capture_output=True, text=True, env=env)
    bs = json.loads(r.stdout or "{}")
    check(r.returncode == 0 and any("error" in s for s in bs.get("sources", [])) and not bs.get("detected"),
          f"a database damaged partway: an error, not a partial count: {bs.get('sources')} {[(x['vendor'], x['browser']['visits']) for x in bs.get('detected', [])]}")
    check(os.listdir(tmp) == [], f"no temporary copy left after the errors: {os.listdir(tmp)}")

    md = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--history", hist, "--no-apps", "--as-of", AS_OF], capture_output=True, text=True, env=env).stdout
    check("# Software found on this computer" in md and "nothing was sent anywhere" in md, "the readable list")

    r = subprocess.run([OPTUM, "discover", "--catalog", CATALOG, "--detected", out, "--as-of", AS_OF, "-f", "json"], capture_output=True, text=True)
    check(r.returncode == 0, f"discover --detected: {r.stderr[-300:]}")
    ds = {t["vendor"]: t for t in json.loads(r.stdout or "{}").get("tools", [])}
    h = ds.get("HubSpot", {})
    check("browser history" in h.get("seen_in", []) and h.get("users", {}).get("seen") == 1 and h["users"].get("active") == 1,
          f"discover: HubSpot used, one person, active: {h}")
    check("its website, in browser history" in ds.get("Salesforce", {}).get("seen_in", []) and ds["Salesforce"].get("users", {}).get("active", 0) == 0,
          f"discover: Salesforce's website only, not use: {ds.get('Salesforce')}")
    check("installed apps" in ds.get("Notion", {}).get("seen_in", []), "discover: Notion installed")

    # The usual places, in a stand-in home folder.
    home = os.path.join(d, "home")
    def firefox_like(rel):
        os.makedirs(os.path.join(home, rel))
        db = sqlite3.connect(os.path.join(home, rel, "places.sqlite"))
        db.executescript("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT); CREATE TABLE moz_historyvisits (id INTEGER PRIMARY KEY, place_id INTEGER, visit_date INTEGER);")
        db.execute("INSERT INTO moz_places VALUES (1, 'https://app.hubspot.com/x')")
        db.execute("INSERT INTO moz_historyvisits (place_id, visit_date) VALUES (1, ?)", (int((END - 2 * DAY) * 1e6),))
        db.commit()
        db.close()
    firefox_like(".config/mozilla/firefox/abc.default-release")
    firefox_like(".librewolf/xyz.default-default")
    firefox_like(".zen/Profiles/p1.Default")
    henv = dict(env, HOME=home, XDG_CONFIG_HOME=os.path.join(home, ".config"))
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--no-apps", "--as-of", AS_OF, "-f", "json"], capture_output=True, text=True, env=henv)
    hrep = json.loads(r.stdout or "{}")
    browsers = sorted(s.get("browser") for s in hrep.get("sources", []) if "error" not in s)
    check(browsers == ["Firefox", "LibreWolf", "Zen"], f"the usual places: Firefox's ~/.config/mozilla, LibreWolf, Zen's Profiles folder: {hrep.get('sources')}")
    hb = next((x for x in hrep.get("detected", []) if x["vendor"] == "HubSpot"), {}).get("browser", {})
    check(hb.get("visits") == 3, f"each browser's visit counted: {hb}")
    empty = os.path.join(d, "empty-home")
    os.makedirs(empty)
    r = subprocess.run([OPTUM, "detect", "--catalog", CATALOG, "--no-apps", "--as-of", AS_OF, "-f", "json"], capture_output=True, text=True, env=dict(env, HOME=empty))
    srcs = json.loads(r.stdout or "{}").get("sources", [])
    check(any("no browser history found" in s.get("error", "") for s in srcs), f"no browser at all: said so: {srcs}")

print("detect: " + ("ok" if not fails else "FAIL\n  " + "\n  ".join(fails)))
sys.exit(1 if fails else 0)
