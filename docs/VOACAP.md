# VOACAP — the propagation prediction beside what is heard

Asked by Dan OK1HRA, 2026-12-04: what VOACAP DX Charts (voacap.com/dx)
shows, but on IonoSpotter's own page and computed here — a layer of the
azimuthal map (the reliability from every DXCC on one band at one UTC hour)
and, after a call in the DX cluster, its DXCC's day as a wheel (24 hours
round, the bands as rings), the hour now and the spot's band marked.

## Decisions

- **voacap.com is not asked.** DX Charts' code and any API are not public;
  its engine is. VOACAP is NTIA/ITS's program (not subject to copyright in
  the U.S.), and **voacapl** is its Linux port by James Watson HZ1JW (his
  changes CC0; only `dst2csv`/`dst2ascii` are GPL-3, not used).
- **The system's voacapl, not built in** (Dan, 2026-12-04). Debian 12/13
  and Ubuntu package it (`voacapl` + `voacapl-data`, 0.7.6);
  `packaging/install.sh` installs it. No Fortran in our build, no 4 MB of
  coefficients in the AppImage. Without it the page shows nothing of VOACAP
  and Settings → System → Propagation says why.
- **Its data stays read-only.** `voacapl --run-dir=<state>/voacap/run
  /usr/share/voacapl/itshfbc voacapx.dat voacapx.out` writes only into the
  run directory (gain01/02.dat, the output): no `makeitshfbc`, no
  `~/itshfbc`.
- **One run a DXCC, every DXCC of the map** (342 points of
  `DXCC_PREFIX_LABELS`, the point SkMap.locate puts a call at; dxcc.c lists
  them). One card holds 24 hours × 10 bands. Measured on hra2: 0.06 s a run,
  5 s for all (15 s beside two mock bands decoding). Since 2026-12-04 each
  DXCC six times (the path × the station's size, below): 2052 runs, ~40 s
  once a day, the page's default (short path, medium) first. Once a day at 00:10 UTC;
  the result is kept in `<state>/voacap/pred.bin` under its key (locator,
  month, SSN, the parameters), so a restart does not run it again.
- **A DXCC point under 100 km is no path** (the home DXCC's point, often).
- **The map's layer is a weighted mean, not a sum** (REL is no count): a
  Gaussian round each point, faded where no point is near; the map's heat
  colours, nothing under 10 %. HEAT and VOACAP are one at a time and both
  hide the spots' layers.

## The model

The DXCC's point transmits, this station receives (it is a skimmer: what
reaches us). Method 30 (VOACAP's short/long path blend, as VOACAP Online),
CCIR coefficients.

**The path and the station's size** (Dan, 2026-12-04: SP/LP and
SMALL/MEDIUM/BIG on the wheel and on the map's VOACAP bar, this browser's
choice — localStorage `skvoa`; default the short path and a medium
station). The long path is the great circle's other way, through the
antipode: CIRCUIT's path field `L` **and** the integer after it `1`
(voacapw writes `a1, 1x, i5` = `ipath − 1`; an `L` with `0` is read as the
short path — the output's header then says `AZIMUTHS <Long>`, the distance
40 030 km − the short one). Not METHOD 21 ("forced long path"): that is
VOACAP's long-distance model on the short great circle. The medium station
is `power_w` and `gain_dbi`; small is 10 dB under, big 10 dB over
(`SKIM_HD_VOACAP_SIZE_DB`) — with the defaults 10 W, 100 W and 1 kW between
isotropic antennas. `/api/voacap` takes `&path=sp|lp&size=s|m|b`; pred.bin
(`IONOSPOTTER-VOACAP 2`) holds the six variants a DXCC.

| `[voacap]` | default | |
|---|---|---|
| `power_w` | 100 | the stations heard |
| `gain_dbi` | 0 | theirs plus ours; folded into the power (isotropic antennas both ends) |
| `noise` | residential (−145 dBW at 3 MHz) | noisy −140, rural −150, quiet −153, or the number |
| `min_angle` | 3° | |
| `req_snr` | 24 dB in 1 Hz | ≈ −3 dB in 500 Hz: what a skimmer still copies |
| `ssn` | NOAA SWPC | the month's predicted smoothed SSN |

The frequencies are the bands' CW parts: 1.83, 3.53, 5.36, 7.03, 10.12,
14.03, 18.08, 21.03, 24.90, 28.03 MHz. **160 m lies under VOACAP's 2–30
MHz**: voacapl computes 1.83 MHz, but its noise as at 2 MHz (`pwrdb.for`);
the wheel says so.

Isotropic antennas make REL lower than VOACAP Online's "Basic" station
setup (real antennas with gain); `gain_dbi` brings it closer. Its shape —
which band, which hour, which direction — is what the page is for.

## The sunspot number

`https://services.swpc.noaa.gov/json/solar-cycle/predicted-solar-cycle.json`
(`"time-tag": "YYYY-MM", "predicted_ssn": N`), fetched when the kept
`<state>/voacap/ssn.json` lacks the month or is over 20 days old; nothing
of the station goes with the request (User-Agent `ionospotter/<version>`).
NOAA out of reach: the kept file while it lists the month, else **the file
built in** — `data/swpc-predicted-solar-cycle.json`, NOAA's list as the
release had it (public domain, ~17 kB, about four and a half years ahead;
GResource `/ionospotter/data/`, not served by the page). So a machine that
never reaches the internet has a prediction from its first start (Dan,
2026-12-04: "the last NOAA file part of the install, as the default"). Only
a month no file lists (or no SSN at all) leaves it without: the reason on the
page, a try every hour, `[voacap] ssn` to set one by hand. A kept file wins
over the built-in one while it lists the month, even when a newer release
brought a fresher built-in: it is what this machine last heard from NOAA.
`tools/update-ssn.sh` renews the built-in file before a release (it refuses a
list that ends under a year ahead).

## voacapl's output

Method 30 writes a page an hour. A row is 6 columns, then 5-column fields:
field 0 under the hour's MUF, fields 1–10 the frequencies of the card, field
11 `-`; the label from column 66 (`FREQ`, `REL`, `SNR`, `MUFday`, …). The
`FREQ` row carries the hour in columns 0–5 (1–24; 24 = 00 UTC) and the MUF in
field 0. REL is 0.00–1.00, SNR whole dB (−840 happens: clamped to −128).
The gate's fixture `tests/voacap/zd7-jo60wa-202612-ssn50.out` is voacapl
0.7.6's output of `ionospotter-voacap-test --card`.

## Where it is

`src/headless/voacap.c` (card, parser, NOAA, the thread, pred.bin, JSON),
`/api/voacap` (`?band=&hour=` the layer, `?p=` a DXCC's day, else the
status; as `/api/spots` for who may see it), status.json `voacap`;
`web/voacap.js` (cache, the wheel), `web/map.js` (the layer, its bar),
`web/dxc.js` (the icon after a call). Gate `voacap` (the runs skip, said so,
without voacapl). `SKIM_VOACAP_DELAY_S`, `SKIM_VOACAPL`,
`SKIM_VOACAP_SSN_URL` are the gates' stand-ins; the gate checks the SSN's
order without the internet (built-in, kept, kept-but-old, fetched).
