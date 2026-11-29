"""stats.py — the numbers: recall + McNemar, bust rate, latency, sensitivity,
per band, over time, and the frequency histograms — for a time range.

Every metric is reported on its own; nothing is folded into one score.
A verdict is given only when the test says the difference is unlikely to be
chance (p < 0.05) and there is enough data; otherwise "undecided".
"""
import math
from statistics import median

from .intervals import Membership, clip, intersect, normalize, subtract, total

ALPHA = 0.05
MIN_DISCORDANT = 20
LAT_EDGES = [-300, -120, -60, -30, -10, -3, 3, 10, 30, 60, 120, 300]
SNR_STEP = 5
WPM_EDGES = [15, 20, 25, 30, 35]


def wilson(k, n, z=1.96):
    if n == 0:
        return None, None
    p = k / n
    d = 1 + z * z / n
    c = (p + z * z / (2 * n)) / d
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / d
    return max(0.0, c - h), min(1.0, c + h)


def binom_two_sided(k, n):
    """Exact two-sided p of k successes in n trials at p = 1/2 (McNemar,
    sign test)."""
    if n == 0:
        return 1.0
    k = min(k, n - k)
    lg = math.lgamma
    tail = sum(math.exp(lg(n + 1) - lg(i + 1) - lg(n - i + 1) - n * math.log(2))
               for i in range(k + 1))
    return min(1.0, 2 * tail)


def two_prop(k1, n1, k2, n2):
    """Two-sided p of a difference of two proportions (pooled z test)."""
    if n1 == 0 or n2 == 0:
        return 1.0
    p = (k1 + k2) / (n1 + n2)
    se = math.sqrt(p * (1 - p) * (1 / n1 + 1 / n2))
    if se == 0:
        return 1.0
    z = abs(k1 / n1 - k2 / n2) / se
    return math.erfc(z / math.sqrt(2))


def prop(k, n):
    lo, hi = wilson(k, n)
    return {"k": k, "n": n, "p": (k / n) if n else None, "lo": lo, "hi": hi}


def quantile(v, q):
    if not v:
        return None
    v = sorted(v)
    i = (len(v) - 1) * q
    a, b = int(math.floor(i)), int(math.ceil(i))
    return v[a] + (v[b] - v[a]) * (i - a)


def counted(e, X):
    """An episode of side X that the bust rate counts: a held one (another
    station's frequency, match.py) is neither right nor busted — counted
    on its own (held_block)."""
    return e[X] is not None and e["cat"] != "held"


def held_block(evs):
    """Each side's episodes on another station's frequency (match.py
    "held"), of all its episodes."""
    out = {}
    for X in ("L", "R"):
        n = sum(e[X] is not None for e in evs)
        out[X] = prop(sum(e["cat"] == "held" and e[X] is not None for e in evs), n)
    return out


def recall_block(evs):
    U = [e for e in evs if e["inU"]]
    n = len(U)
    kL = sum(e["cL"] for e in U)
    kR = sum(e["cR"] for e in U)
    b = sum(e["cL"] and not e["cR"] for e in U)
    c = sum(e["cR"] and not e["cL"] for e in U)
    p = binom_two_sided(b, b + c)
    diff = (b - c) / n if n else None
    lo = hi = None
    if n:
        se = math.sqrt(max(0.0, b + c - (b - c) ** 2 / n)) / n
        lo, hi = diff - 1.96 * se, diff + 1.96 * se
    if b + c < MIN_DISCORDANT:
        verdict = "undecided — only %d stations seen by just one skimmer (need %d)" % (
            b + c, MIN_DISCORDANT)
        winner = None
    elif p >= ALPHA:
        verdict = "undecided — no significant difference (p = %.2g)" % p
        winner = None
    else:
        winner = "L" if b > c else "R"
        verdict = "%s finds more stations: %d vs %d found by one only (p = %.2g)" % (
            winner, max(b, c), min(b, c), p)
    return {"n": n, "L": prop(kL, n), "R": prop(kR, n), "b": b, "c": c, "p": p,
            "diff": diff, "diff_lo": lo, "diff_hi": hi, "winner": winner,
            "verdict": verdict}


def bust_block(evs):
    nL = sum(counted(e, "L") for e in evs)
    nR = sum(counted(e, "R") for e in evs)
    kL = sum(e["bL"] for e in evs)
    kR = sum(e["bR"] for e in evs)
    p = two_prop(kL, nL, kR, nR)
    if min(nL, nR) < 30:
        winner, verdict = None, "undecided — too few episodes"
    elif p >= ALPHA:
        winner, verdict = None, "undecided — no significant difference (p = %.2g)" % p
    else:
        winner = "L" if kL / nL < kR / nR else "R"
        verdict = "%s busts fewer calls: %.1f %% vs %.1f %% (p = %.2g)" % (
            winner, 100 * min(kL / nL, kR / nR), 100 * max(kL / nL, kR / nR), p)
    return {"L": prop(kL, nL), "R": prop(kR, nR), "p": p, "winner": winner,
            "verdict": verdict}


def breakdown_block(evs):
    """Every episode of each side in one partition, so recall and bust rate
    can be read off the same bar. Inside the real-station universe U a side
    either found the station, busted it (a resolved bust pair: the other side
    had the confirmed call, so the buster counts it as missed) or never
    reported it. Outside U: calls nobody can confirm (a lone bust: in the bust
    rate, but no real station behind it, so recall cannot see it), bust pairs
    the referee cannot settle, and L's real calls that R heard only as non-CQ.
    found + lost + missed = recall's n; lost + unverified = the bust rate's k.

    The same partition per unique call ("calls": bands and times folded).
    Inside the real calls: found, busted and never right, missed. Outside:
    each of the side's own call strings that is not a found real call —
    verified but outside U (R heard it without CQ), only ever in an unsettled
    pair, or confirmed by nobody (its busts, the busted strings of lost pairs
    included), or a real call only on another station's frequency (held).
    found + nonCQ + held + unresolved + unverified = the side's unique
    calls; found + nonCQ = its verified calls.

    found_scp (a part of found, not a segment of its own): found stations
    only MASTER.SCP vouches for — no RBN skimmer near it, the other side
    never spotted it. A misread landing on a real but absent call counts as
    found there (live v3, 2026-11-15..17: 550 of L's 2882, R 16), so a
    change that removes such reads lowers recall without losing a station."""
    real = {e["call"] for e in evs if e["inU"]}
    out = {"n": sum(e["inU"] for e in evs), "calls_real": len(real)}
    for X in ("L", "R"):
        c, b = "c" + X, "b" + X
        own = [e for e in evs if e[X] is not None]
        found = {e["call"] for e in evs if e["inU"] and e[c]}
        lost = {e["call"] for e in evs if e["inU"] and e[b]} - found
        ok = {e[X]["call"] for e in own if not e[b] and e["cat"] != "held"
              and not (e["cat"] == "bust" and not e["inU"])} - found
        held = {e[X]["call"] for e in own if e["cat"] == "held"} - found - ok
        unres = {e[X]["call"] for e in own if e["cat"] == "bust" and not e["inU"]} - found - ok - held
        rest = {e[X]["call"] for e in own} - found - ok - held - unres
        out[X] = {
            "found": sum(e["inU"] and e[c] for e in evs),
            "found_scp": sum(e["inU"] and e[c] and e["v"] == "scp" and e["cat"] != "match"
                             for e in evs),
            "lost": sum(e["inU"] and e[b] for e in evs),
            "missed": sum(e["inU"] and not e[c] and not e[b] for e in evs),
            "unverified": sum(not e["inU"] and e[b] for e in evs),
            "unresolved": sum(e["cat"] == "bust" and not e["inU"] for e in own),
            "nonCQ": sum(e["cat"] == "nonCQ" for e in own),
            "held": sum(e["cat"] == "held" for e in own),
            "episodes": len(own),
            "calls": {"found": len(found), "lost": len(lost),
                      "missed": len(real - found - lost), "unverified": len(rest),
                      "unresolved": len(unres), "nonCQ": len(ok), "held": len(held),
                      "own": len(found | ok | held | unres | rest)}}
    return out


def phased(A, ta, tb):
    """L's phased-band CQ spots in [ta, tb) (match.py A.phased), or None:
    {"spot": n, "band": n, "off": n — how G_A was known ("off": the band on
    antenna A alone), "mean_db": mean G_A taken off, "dropped": n under L's
    floor on IN1, "floor": that floor (dB, L's scale), "bands": [...]}."""
    rows = [r for r in getattr(A, "phased", ()) if ta <= r[0] < tb]
    if not rows:
        return None
    out = {"spot": 0, "band": 0, "off": 0}
    for r in rows:
        out[r[1]] += 1
    g = [r[2] for r in rows if r[1] in ("spot", "band")]
    out["mean_db"] = round(sum(g) / len(g), 2) if g else None
    out["dropped"] = sum(1 for r in rows if r[4])
    out["floor"] = getattr(A, "phase_floor", None)
    out["bands"] = sorted({r[3] for r in rows})
    return out


def hourly(evs, ta, tb, common):
    """breakdown_block per UTC hour, trimmed to the hours with compared time."""
    hrs = [(t, t + 3600) for t in range(int(ta - ta % 3600), int(tb), 3600)]
    hrs = [h for h in hrs if total(clip(common, *h)) > 0]
    if not hrs:
        return []
    t0, t1 = hrs[0][0], hrs[-1][0]
    by = {}
    for e in evs:
        by.setdefault(int(e["t0"] - e["t0"] % 3600), []).append(e)
    return [dict(breakdown_block(by.get(t, [])), t=t, common_s=total(clip(common, t, t + 3600)))
            for t in range(t0, t1 + 1, 3600)]


def latency_block(evs):
    lat = [e["lat"] for e in evs if e["cat"] == "match" and e["lat"] is not None]
    Lf = sum(x > 3 for x in lat)            # R later → L first
    Rf = sum(x < -3 for x in lat)
    ties = len(lat) - Lf - Rf
    p = binom_two_sided(Lf, Lf + Rf)
    if Lf + Rf < MIN_DISCORDANT:
        winner, verdict = None, "undecided — too few matched stations"
    elif p >= ALPHA:
        winner, verdict = None, "undecided — no significant difference (p = %.2g)" % p
    else:
        winner = "L" if Lf > Rf else "R"
        verdict = "%s spots first: %d vs %d times (median R−L %+.0f s, p = %.2g)" % (
            winner, max(Lf, Rf), min(Lf, Rf), median(lat), p)
    edges = [-math.inf] + LAT_EDGES + [math.inf]
    hist = [{"lo": edges[i], "hi": edges[i + 1],
             "n": sum(edges[i] <= x < edges[i + 1] for x in lat)}
            for i in range(len(edges) - 1)]
    for h in hist:
        h["lo"] = None if h["lo"] == -math.inf else h["lo"]
        h["hi"] = None if h["hi"] == math.inf else h["hi"]
    return {"n": len(lat), "median": median(lat) if lat else None,
            "q1": quantile(lat, .25), "q3": quantile(lat, .75),
            "L_first": Lf, "R_first": Rf, "ties": ties, "p": p, "winner": winner,
            "verdict": verdict, "hist": hist}


def bins_block(evs, key, edges):
    U = [e for e in evs if e["inU"] and e[key] is not None]
    every = [e for e in evs if e[key] is not None]
    edges = [-math.inf] + edges + [math.inf]
    out = []
    for i in range(len(edges) - 1):
        lo, hi = edges[i], edges[i + 1]
        g = [e for e in U if lo <= e[key] < hi]
        # the bust rate in the bin: every episode of a side, as bust_block
        a = [e for e in every if lo <= e[key] < hi]
        b = sum(e["cL"] and not e["cR"] for e in g)
        c = sum(e["cR"] and not e["cL"] for e in g)
        out.append({"lo": None if lo == -math.inf else lo,
                    "hi": None if hi == math.inf else hi, "n": len(g),
                    "L": prop(sum(e["cL"] for e in g), len(g)),
                    "R": prop(sum(e["cR"] for e in g), len(g)),
                    # of the stations R caught, how many L caught too: with
                    # events on R's scale this is the one per-bin number no
                    # side's SNR estimate can bias
                    "LofR": prop(sum(e["cL"] and e["cR"] for e in g),
                                 sum(e["cR"] for e in g)),
                    "bustL": prop(sum(e["bL"] for e in a), sum(counted(e, "L") for e in a)),
                    "bustR": prop(sum(e["bR"] for e in a), sum(counted(e, "R") for e in a)),
                    "b": b, "c": c, "p": binom_two_sided(b, b + c)})
    return out


def snr_edges(evs):
    v = [e["snr"] for e in evs if e["inU"] and e["snr"] is not None]
    if not v:
        return [10, 15, 20, 25, 30]
    lo = int(math.floor(quantile(v, .05) / SNR_STEP)) * SNR_STEP
    hi = int(math.ceil(quantile(v, .95) / SNR_STEP)) * SNR_STEP
    return list(range(lo + SNR_STEP, hi, SNR_STEP)) or [lo + SNR_STEP]


def band_rows(A, evs, common):
    rows = []
    for band, lo, hi in A.win.bands:
        g = [e for e in evs if e["band"] == band]
        U = [e for e in g if e["inU"]]
        lat = [e["lat"] for e in g if e["cat"] == "match" and e["lat"] is not None]
        rows.append({
            "band": band, "lo": lo, "hi": hi, "n": len(U),
            "L": prop(sum(e["cL"] for e in U), len(U)),
            "R": prop(sum(e["cR"] for e in U), len(U)),
            "match": sum(e["cat"] == "match" for e in g),
            "onlyL": sum(e["cat"] == "only-L" and e["inU"] for e in g),
            "onlyR": sum(e["cat"] == "only-R" and e["inU"] for e in g),
            "nonCQ": sum(e["cat"] == "nonCQ" for e in g),
            "bustL": sum(e["bL"] for e in g), "bustR": sum(e["bR"] for e in g),
            "epsL": sum(counted(e, "L") for e in g),
            "epsR": sum(counted(e, "R") for e in g),
            "heldL": sum(e["cat"] == "held" and e["L"] is not None for e in g),
            "heldR": sum(e["cat"] == "held" and e["R"] is not None for e in g),
            "p": binom_two_sided(sum(e["cL"] and not e["cR"] for e in U),
                                 sum(e["cL"] != e["cR"] for e in U)),
            "lat": median(lat) if lat else None,
            # compared time the local skimmer had this band paused (not compared)
            "off_s": total(intersect(common, getattr(A, "off", {}).get(band, [])))})
    return rows


def timeline(A, evs, ta, tb, common):
    span = tb - ta
    step = 3600 if span <= 3 * 86400 else 21600 if span <= 21 * 86400 else 86400
    t = ta - ta % step
    rows = []
    while t < tb:
        u = t + step
        g = [e for e in evs if t <= e["t0"] < u]
        U = [e for e in g if e["inU"]]
        rows.append({"t": t, "n": len(U), "L": sum(e["cL"] for e in U),
                     "R": sum(e["cR"] for e in U),
                     "bustL": sum(e["bL"] for e in g), "bustR": sum(e["bR"] for e in g),
                     "common_s": total(clip(common, t, u))})
        t = u
    spans = clip(A.spans, ta, tb)
    # compared, but while the local skimmer ran another decoder
    other = clip([(a, b) for a, b, eng in A.segments
                  if A.engine is not None and eng != A.engine], ta, tb)
    # everything else in the range that was not compared: outages inside a
    # session and the gaps with no recording at all
    outages = subtract(subtract([(ta, min(tb, A.computed))], common), other)
    # not compared because one side's feed was up but spotted nothing
    dead = [(x, y, side) for a, b, side in A.dead for x, y in clip([(a, b)], ta, tb)]
    outages = subtract(outages, normalize([(a, b) for a, b, _ in dead]))
    # taken out by hand ([excluded] in compare.ini)
    excl = [(x, y, why) for a, b, why in A.params.get("excluded", ())
            for x, y in clip([(a, b)], ta, tb)]
    outages = subtract(outages, normalize([(a, b) for a, b, _ in excl]))
    rbn_down = []
    for a, b in spans:
        cur = a
        for c, d in clip(A.rbn_up, a, b):
            if c > cur:
                rbn_down.append((cur, c))
            cur = d
        if cur < b:
            rbn_down.append((cur, b))
    return {"step": step, "rows": rows, "outages": outages, "other": other,
            "dead": [{"side": s, "t0": a, "t1": b} for a, b, s in dead],
            "excluded": [{"t0": a, "t1": b, "why": w} for a, b, w in excl],
            "rbn_down": rbn_down,
            "silences": [s for s in A.silences if s["t1"] > ta and s["t0"] < tb]}


def histograms(A, ta, tb):
    """Spots per kHz — of the compared time only: a side whose feed was down
    or dead must not show the other side's spots against nothing."""
    inside = Membership(A.common)
    out = []
    for band, clo, chi in A.win.bands:
        lo, hi = A.win.region(band)
        lo, hi = math.floor(lo), math.ceil(hi)
        n = hi - lo
        L, R, Rall = [0] * n, [0] * n, [0] * n
        for src, cq_only, dst in ((A.Lall, True, L), (A.Rall, True, R), (A.Rall, False, Rall)):
            for sp in src:
                if not (ta <= sp.t < tb) or not (lo <= sp.f < hi) or sp.t not in inside:
                    continue
                if cq_only and sp.cm not in ("CQ", "TEST", "QRZ"):
                    continue
                dst[int(sp.f - lo)] += 1
        (l0, l1), (r0, r1) = A.win.pairs[band]
        out.append({"band": band, "lo": lo, "hi": hi, "local": [l0, l1],
                    "remote": [r0, r1], "common": [clo, chi],
                    "parts": [list(p) for p in A.win.parts(band)], "L": L, "R": R, "Rall": Rall})
    return out


def overview(A, ta, tb):
    """The headline numbers of one comparison (one local decoder)."""
    evs = [e for e in A.events if ta <= e["t0"] < tb]
    rec, bust, lat = recall_block(evs), bust_block(evs), latency_block(evs)
    return {"common_s": total(clip(A.common, ta, tb)), "n": rec["n"],
            "recall": {k: rec[k] for k in ("L", "R", "b", "c", "p", "winner")},
            "bust": {k: bust[k] for k in ("L", "R", "p", "winner")},
            "latency": {k: lat[k] for k in ("n", "median", "L_first", "R_first", "p", "winner")}}


def filtered(A, side, ta, tb):
    inside = Membership(A.common)
    return sum(1 for sp in getattr(A, "filtered", {}).get(side, ())
               if ta <= sp.t < tb and sp.cm in ("CQ", "TEST", "QRZ") and sp.t in inside)


def summarize(A, ta, tb):
    evs = [e for e in A.events if ta <= e["t0"] < tb]
    common = clip(A.common, ta, tb)
    cats = {}
    for e in evs:
        k = e["cat"]
        if k in ("only-L", "only-R") and not e["inU"]:
            k += " unverified"
        if k == "bust" and not e["inU"]:
            k = "bust unresolved"
        cats[k] = cats.get(k, 0) + 1
    rec = recall_block(evs)
    bust = bust_block(evs)
    # the RBN reference of [ta, tb) — all of it when the range covers the store
    count = getattr(A, "rbn_count", None)
    rbn_n, rbn_own = count(ta, tb) if count else (A.rbn_n, A.rbn_own)
    lat = latency_block(evs)
    verdicts = [("Recall", rec["winner"], rec["verdict"]),
                ("Precision", bust["winner"], bust["verdict"]),
                ("Speed", lat["winner"], lat["verdict"])]
    return {
        "range": {"from": ta, "to": tb},
        "params": A.params,
        "windows": A.win.to_json(),
        "sessions": A.sessions,
        "time": {"span_s": total(clip(A.spans, ta, tb)), "common_s": total(common),
                 "common_from": common[0][0] if common else None,
                 "common_to": common[-1][1] if common else None,
                 "rbn_s": total(clip(A.rbn_up, ta, tb))},
        "counts": {
            "spots_L": sum(ta <= sp.t < tb for _, sp in A.Lin),
            "spots_R": sum(ta <= sp.t < tb for _, sp in A.Rcq),
            "spots_R_all": sum(ta <= sp.t < tb for _, sp in A.Rin),
            "events": len(evs), "rbn_spots": rbn_n, "rbn_own": rbn_own,
            # CQ spots of the compared time the local callsign filter left out
            **{"filtered_" + k: filtered(A, k, ta, tb) for k in ("L", "R")},
            # L's CQ spots of a phased band (match.py A.phased): their SNR taken
            # back to antenna A alone — from the spot's own record or its band's
            # median; "off" = the band on antenna A alone then
            "phased_L": phased(A, ta, tb)},
        "cats": cats,
        "recall": rec, "bust": bust, "latency": lat,
        "held": held_block(evs),
        "breakdown": breakdown_block(evs),
        "hourly": hourly(evs, ta, tb, common),
        "snr": {"offset": A.snr_offset, "offset_n": A.snr_offset_n, "scale": "R",
                "curve": [list(p) for p in A.snr_curve],
                "bins": bins_block(evs, "snr", snr_edges(evs))},
        "wpm": {"bins": bins_block(evs, "wpm", WPM_EDGES)},
        "bands": band_rows(A, evs, common),
        "timeline": timeline(A, evs, ta, tb, common),
        "hist": histograms(A, ta, tb),
        "verdicts": [{"metric": m, "winner": w, "text": t} for m, w, t in verdicts],
    }
