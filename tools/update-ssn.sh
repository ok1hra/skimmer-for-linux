#!/usr/bin/env bash
# Renew the built-in NOAA SWPC sunspot prediction (data/, the VOACAP
# prediction's SSN on a machine that never reaches NOAA) — before a release.
# It checks the file is NOAA's list (YYYY-MM, predicted_ssn) and covers the
# coming year, then replaces data/swpc-predicted-solar-cycle.json.
set -euo pipefail
cd "$(dirname "$0")/.."
URL=https://services.swpc.noaa.gov/json/solar-cycle/predicted-solar-cycle.json
T=$(mktemp)
trap 'rm -f "$T"' EXIT
curl -fsS --max-time 60 -o "$T" "$URL"
python3 -I - "$T" <<'PY'
import json, sys, datetime
d = json.load(open(sys.argv[1]))
tags = [x['time-tag'] for x in d if isinstance(x.get('predicted_ssn'), (int, float))]
now = datetime.date.today()
need = f"{now.year + 1:04d}-{now.month:02d}"
if not tags or tags[-1] < need:
    sys.exit(f"NOAA's list ends {tags[-1] if tags else 'nowhere'}: under a year ahead ({need}) — not taken")
print(f"{len(tags)} months, {tags[0]} … {tags[-1]}")
PY
mv "$T" data/swpc-predicted-solar-cycle.json
trap - EXIT
echo "data/swpc-predicted-solar-cycle.json renewed — commit it with the release"
