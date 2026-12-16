#!/usr/bin/env python3
"""Turn a simple JSON channel spec into the CSVs that `anytone-cli build` imports.

  make_codeplug_csv.py spec.json outdir

writes outdir/channels.csv, outdir/zones.csv and outdir/scanlists.csv.

spec.json:
{
  "channels": [
    {"name": "GMRS 1", "rx": 462.5625, "tx": 462.5625, "mode": "fm", "bw": "12.5K", "power": "Low",
     "tone_tx": null, "tone_rx": null, "zone": "GMRS", "scanlist": "GMRS"},
    {"name": "W2ABC North", "rx": 444.125, "tx": 449.125, "tone_tx": 123.0, "zone": "Local FM", "scanlist": "Local FM"},
    {"name": "K2ABC TS1", "rx": 444.5, "tx": 449.5, "mode": "dmr", "cc": 1, "slot": 1, "tg": 3100,
     "radio_id": "Alice", "rxgroup": "Local", "zone": "Local DMR", "scanlist": "Local DMR"}
  ],
  "zone_order": ["GMRS", "Local FM", "Local DMR"]
}
"zone_order" is optional (default: order of first appearance). When given, it names every zone exactly once.

Defaults: mode fm, bw 25K (fm) / 12.5K (dmr), power High, no tones, color code 1, slot 1, receive group None.
Tones are a CTCSS frequency (123.0) or a DCS code (D023N, D023I). "tg" is the DMR ID of a talkgroup, "radio_id" the
name of a radio ID and "rxgroup" the name of a receive group; all three must exist in the files given to `build`.
Channels land in slots 1..N in the order given. Zones and scan lists are built from the "zone"/"scanlist" fields and
reference channels by name + frequency (never by slot number), so the order of channels never breaks them. The first
channel of a zone is its A channel, the second its B channel (the first again for a zone of one).
Limits (D878UVII): 4000 channels, 250 zones x 250 channels, 250 scan lists x 50 channels, names of 1 to 16 bytes
without '|'; (name, rx, tx) is unique.
"""
import csv, json, os, re, sys

CTCSS = ["62.5","67.0","69.3","71.9","74.4","77.0","79.7","82.5","85.4","88.5","91.5","94.8","97.4","100.0","103.5",
         "107.2","110.9","114.8","118.8","123.0","127.3","131.8","136.5","141.3","146.2","151.4","156.7","159.8",
         "162.2","165.5","167.9","171.3","173.8","177.3","179.9","183.5","186.2","189.9","192.8","196.6","199.5",
         "203.5","206.5","210.7","218.1","225.7","229.1","233.6","241.8","250.3","254.1"]
POWER = ["Low", "Mid", "High", "Turbo"]
BANDWIDTH = ["12.5K", "25K"]
MAX_CHANNELS, MAX_ZONES, MAX_ZONE_MEMBERS, MAX_SCANLISTS, MAX_SCANLIST_MEMBERS = 4000, 250, 250, 250, 50

def die(msg):
    sys.exit("make_codeplug_csv.py: %s" % msg)

def f(v):  # frequency string as the CPS writes it
    return "%.5f" % float(v)

def tone(v, what):
    if v in (None, "", "Off"): return "Off"
    s = str(v)
    if re.fullmatch(r"D[0-7]{3}[NI]", s): return s
    try: s = "%.1f" % float(s)
    except ValueError: s = ""
    if s not in CTCSS: die("%s: unknown CTCSS tone or DCS code %r" % (what, v))
    return s

def label(name, what):
    if not isinstance(name, str) or not 1 <= len(name.encode("utf-8")) <= 16 or "|" in name:
        die("%s %r must be 1 to 16 bytes without '|'" % (what, name))
    return name

def number(c, key, what, lo, hi, default):
    v = c.get(key, default)
    if isinstance(v, bool) or not isinstance(v, int) or not lo <= v <= hi: die("%s: %s must be a whole number %d..%d" % (what, key, lo, hi))
    return v

def choice(c, key, what, values, default):
    v = c.get(key, default)
    if v not in values: die("%s: %s must be one of %s" % (what, key, ", ".join(values)))
    return v

def main(spec_path, outdir):
    try:
        with open(spec_path) as fh: spec = json.load(fh)
    except (OSError, ValueError) as e:
        die("%s: %s" % (spec_path, e))
    chans = spec.get("channels") if isinstance(spec, dict) else None
    if not isinstance(chans, list) or not chans: die("spec needs a non-empty \"channels\" list")
    if len(chans) > MAX_CHANNELS: die("more than %d channels" % MAX_CHANNELS)
    seen = set()
    zones, scans, rows = {}, {}, []
    for i, c in enumerate(chans, 1):
        if not isinstance(c, dict): die("channel %d is not an object" % i)
        name = label(c.get("name"), "channel %d name" % i)
        what = "channel %r" % name
        for k in ("rx", "tx"):
            if isinstance(c.get(k), bool) or not isinstance(c.get(k), (int, float)) or c[k] <= 0: die("%s: %s must be a frequency in MHz" % (what, k))
        mode = choice(c, "mode", what, ["fm", "dmr"], "fm")
        dmr = mode == "dmr"
        key = (name, f(c["rx"]), f(c["tx"]))
        if key in seen: die("duplicate channel %s" % (key,))
        seen.add(key)
        dec, enc = tone(c.get("tone_rx"), what), tone(c.get("tone_tx"), what)
        tg = number(c, "tg", what, 0, 16777215, 0) if dmr else 0
        cc = number(c, "cc", what, 0, 15, 1) if dmr else ""
        slot = number(c, "slot", what, 1, 2, 1) if dmr else ""
        radio_id = c.get("radio_id", "") if dmr else ""
        scanlist = label(c["scanlist"], "%s scanlist" % what) if c.get("scanlist") else ""
        rows.append([i, name, f(c["rx"]), f(c["tx"]), "D-Digital" if dmr else "A-Analog",
                     choice(c, "power", what, POWER, "High"), choice(c, "bw", what, BANDWIDTH, "12.5K" if dmr else "25K"), dec, enc,
                     tg, radio_id, "Off", "CTCSS/DCS" if (dec != "Off" and not dmr) else "Carrier", "Off", cc, slot,
                     scanlist, c.get("rxgroup", "None")])
        if c.get("zone"): zones.setdefault(label(c["zone"], "%s zone" % what), []).append(key)
        if scanlist: scans.setdefault(scanlist, []).append(key)
    order = spec.get("zone_order")
    if order is None: order = list(zones)
    if not isinstance(order, list) or sorted(order) != sorted(zones) or len(set(order)) != len(order):
        die("zone_order must list every zone of the channels exactly once; zones: %s, zone_order: %s" % (list(zones), order))
    if len(zones) > MAX_ZONES: die("more than %d zones" % MAX_ZONES)
    if len(scans) > MAX_SCANLISTS: die("more than %d scan lists" % MAX_SCANLISTS)
    for z, m in zones.items():
        if len(m) > MAX_ZONE_MEMBERS: die("zone %s has more than %d channels" % (z, MAX_ZONE_MEMBERS))
    for n, m in scans.items():
        if len(m) > MAX_SCANLIST_MEMBERS: die("scan list %s has more than %d channels" % (n, MAX_SCANLIST_MEMBERS))

    os.makedirs(outdir, exist_ok=True)
    with open(os.path.join(outdir, "channels.csv"), "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["No.","Channel Name","Receive Frequency","Transmit Frequency","Channel Type","Transmit Power","Band Width",
                    "CTCSS/DCS Decode","CTCSS/DCS Encode","Contact TG/DMR ID","Radio ID","Busy Lock/TX Permit","Squelch Mode",
                    "PTT ID","Color Code","Slot","Scan List","Receive Group List"])
        w.writerows(rows)
    with open(os.path.join(outdir, "zones.csv"), "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["No.","Zone Name","Zone Hide","Zone Channel Member","Zone Channel Member RX Frequency",
                    "Zone Channel Member TX Frequency","A Channel","A Channel RX Frequency","A Channel TX Frequency",
                    "B Channel","B Channel RX Frequency","B Channel TX Frequency"])
        for i, z in enumerate(order, 1):
            m = zones[z]
            b = m[1] if len(m) > 1 else m[0]
            w.writerow([i, z, 0, "|".join(k[0] for k in m), "|".join(k[1] for k in m), "|".join(k[2] for k in m),
                        m[0][0], m[0][1], m[0][2], b[0], b[1], b[2]])
    with open(os.path.join(outdir, "scanlists.csv"), "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["Scan List Name","Member","Member RX Frequency","Member TX Frequency"])
        for n, m in scans.items():
            w.writerow([n, "|".join(k[0] for k in m), "|".join(k[1] for k in m), "|".join(k[2] for k in m)])
    print("channels=%d zones=%d scanlists=%d -> %s" % (len(chans), len(order), len(scans), outdir))

if __name__ == "__main__":
    if len(sys.argv) != 3: sys.exit(__doc__)
    main(*sys.argv[1:])
