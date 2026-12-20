#!/usr/bin/env python3
"""Smart Meter Texas API probe (run on the Mac, Python 3.8+ standard library only).

Makes the same HTTPS calls the firmware makes, with the login from
main/config/smt_secrets.h, prints a summary and saves each response (with the token, address,
ESIID and meter number replaced by placeholders) to tools/fixtures/live/ for the host tests.

    python3 -I tools/smt_probe.py          # login, meter list, latest read, interval data
    python3 -I tools/smt_probe.py --odr    # also request a fresh on-demand meter read
                                           # (SMT allows only about 1-2 per hour)

The password is never printed or saved.
"""
import argparse
import datetime
import http.cookiejar
import json
import os
import random
import re
import ssl
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SECRETS = os.path.join(ROOT, "main", "config", "smt_secrets.h")
OUT = os.path.join(ROOT, "tools", "fixtures", "live")
BASE = "https://www.smartmetertexas.com"

# Same headers as the firmware (main/smt/smt_client.c).
UA = ("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/131.0.%d.%d Safari/537.36" % (random.randrange(1001, 9999),
                                                               random.randrange(12, 999)))
HEADERS = {
    "Accept": "application/json, text/plain, */*",
    "Accept-Language": "en-US,en;q=0.9",
    "Cache-Control": "no-cache",
    "Content-Type": "application/json",
    "Origin": BASE,
    "Pragma": "no-cache",
    "Referer": BASE + "/home",
    "User-Agent": UA,
}


def c_string(header, name):
    m = re.search(r'#define\s+%s\s+"((?:[^"\\]|\\.)*)"' % name, header)
    if not m:
        return None
    return re.sub(r"\\(.)", r"\1", m.group(1))


def load_secrets():
    if not os.path.exists(SECRETS):
        sys.exit("Create %s first (copy smt_secrets.h.example)." % os.path.relpath(SECRETS, ROOT))
    text = open(SECRETS, encoding="utf-8").read()
    user, pw, esiid = c_string(text, "SMT_USERNAME"), c_string(text, "SMT_PASSWORD"), c_string(text, "SMT_ESIID")
    if not user or not pw or user == "your-smt-username":
        sys.exit("Set SMT_USERNAME and SMT_PASSWORD in %s." % os.path.relpath(SECRETS, ROOT))
    return user, pw, esiid or ""


class Api:
    def __init__(self):
        self.token = None
        # Cookies are kept and sent back like a browser (and the firmware) does.
        self.opener = urllib.request.build_opener(
            urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()),
            urllib.request.HTTPSHandler(context=ssl.create_default_context()))
        self.redact = {}

    def post(self, path, body, name):
        headers = dict(HEADERS)
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        req = urllib.request.Request(BASE + path, data=json.dumps(body).encode(), headers=headers, method="POST")
        t0 = time.time()
        try:
            with self.opener.open(req, timeout=30) as r:
                status, raw = r.status, r.read()
        except urllib.error.HTTPError as e:
            status, raw = e.code, e.read()
        dt = time.time() - t0
        text = raw.decode("utf-8", "replace")
        print("  POST %-28s -> HTTP %d, %5d bytes, %.1f s" % (path, status, len(raw), dt))
        try:
            data = json.loads(text)
        except ValueError:
            data = None
            print("    (not JSON) %s" % text[:200].replace("\n", " "))
        self.save(name, status, text)
        return status, data

    def save(self, name, status, text):
        os.makedirs(OUT, exist_ok=True)
        for real, fake in self.redact.items():
            if real:
                text = text.replace(real, fake)
        text = re.sub(r'"token"\s*:\s*"[^"]*"', '"token":"REDACTED-TOKEN"', text)
        with open(os.path.join(OUT, "%s.json" % name), "w", encoding="utf-8") as f:
            f.write(text)
        with open(os.path.join(OUT, "%s.status" % name), "w") as f:
            f.write("%d\n" % status)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--odr", action="store_true", help="request a fresh on-demand meter read")
    args = ap.parse_args()
    user, pw, want_esiid = load_secrets()
    api = Api()

    print("1. Login")
    status, data = api.post("/commonapi/user/authenticate",
                            {"username": user, "password": pw, "rememberMe": "true"}, "login")
    if status != 200 or not isinstance(data, dict) or not data.get("token"):
        msg = (data or {}).get("errormessage") or (data or {}).get("message") if isinstance(data, dict) else None
        sys.exit("   login failed (HTTP %d) %s" % (status, msg or ""))
    api.token = data["token"]
    print("   token received (%d characters)" % len(api.token))

    print("2. Meters on the account")
    status, data = api.post("/api/meter", {"esiid": "*"}, "meter")
    meters = (data or {}).get("data") or []
    if not meters:
        sys.exit("   no meters returned")
    meter = next((m for m in meters if want_esiid and m.get("esiid") == want_esiid), meters[0])
    esiid, number = meter.get("esiid"), meter.get("meterNumber")
    for i, m in enumerate(meters):
        print("   [%d] ESIID %s  meter %s  %s" % (i, m.get("esiid"), m.get("meterNumber"),
                                                 "<- used" if m is meter else ""))
        api.redact[str(m.get("esiid"))] = "10000000000000%03d" % i
        api.redact[str(m.get("meterNumber"))] = "MTR%06d" % i
        for k in ("address", "fullAddress", "customerName"):
            if m.get(k):
                api.redact[str(m.get(k))] = "REDACTED %s" % k.upper()
    api.save("meter", status, json.dumps(data))   # re-save with the redactions now known

    print("3. Latest on-demand read")
    status, data = api.post("/api/usage/latestodrread", {"ESIID": esiid}, "latestodrread")
    prev = (data or {}).get("data") or {}
    print("   %s" % {k: prev.get(k) for k in ("odrstatus", "odrdate", "odrread", "odrusage", "responseMessage")})

    if args.odr:
        print("4. Request a fresh read (polling every 15 s, up to 5 min)")
        api.post("/api/ondemandread", {"ESIID": esiid, "MeterNumber": number}, "ondemandread")
        for i in range(20):
            time.sleep(15)
            status, data = api.post("/api/usage/latestodrread", {"ESIID": esiid}, "odr_poll_%02d" % i)
            d = (data or {}).get("data") or {}
            print("   poll %2d: %s %s %s" % (i + 1, d.get("odrstatus"), d.get("odrdate"), d.get("odrread")))
            if d.get("odrstatus") == "COMPLETED" and d.get("odrdate") != prev.get("odrdate") and \
                    float(d.get("odrread") or 0):
                print("   new read accepted")
                break
        else:
            print("   no new read within 5 min (ignored or rate-limited)")

    today = datetime.date.today()
    fmt = lambda d: d.strftime("%m/%d/%Y")
    body = lambda a, b: {"startDate": fmt(a), "endDate": fmt(b), "reportFormat": "JSON", "ESIID": [esiid],
                         "versionDate": None, "readDate": None, "versionNum": None, "dataType": None}
    print("5. 15-minute interval data, yesterday")
    y = today - datetime.timedelta(days=1)
    status, data = api.post("/api/adhoc/intervalsynch", body(y, y), "interval_1day")
    summarize_interval(data)
    print("6. 15-minute interval data, last 7 days in one request")
    status, data = api.post("/api/adhoc/intervalsynch", body(today - datetime.timedelta(days=7), y), "interval_7day")
    summarize_interval(data)
    print("Saved responses to %s" % os.path.relpath(OUT, ROOT))


def summarize_interval(data):
    d = (data or {}).get("data") or {}
    if d.get("errorMessage"):
        print("   errorMessage: %s" % d.get("errorMessage"))
    for e in d.get("energyData") or []:
        rd = (e.get("RD") or "").split(",")
        vals = [float(v.split("-")[0]) for v in rd if v and v.split("-")[0]]
        print("   %s %s: %d slots, %d values, total %.3f kWh, sample %s" %
              (e.get("DT"), e.get("RT"), len(rd), len(vals), sum(vals), rd[:3]))


if __name__ == "__main__":
    main()
