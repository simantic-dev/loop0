#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
python3 - <<'PYTHON'
import hashlib
from pathlib import Path
band = Path("../firmware/ready-to-flash/band.hex")
if hashlib.sha256(band.read_bytes()).hexdigest() != "53199c6b9ea5b40467f90479b080cd613f46e608af93b533fa08aad4457dcc1e":
    raise SystemExit("Unexpected band.hex, expected the LOOPØ E8 release")
PYTHON
tmp=$(mktemp -d build/run.XXXXXX)
echo "Capture: sim/$tmp"
"${SIM:-sim}" run --scenario loop0.yaml --timeout 12 --ascii \
    --record "$tmp/record" --frames "$tmp/frames" --frames-only ble \
    2>&1 | tee "$tmp/console"
if grep -Eq 'FAIL|FATAL|Controller send failed|Invalid SBL|Rejected SBL' "$tmp/console"; then
    exit 1
fi
for phase in 'Zephyr raw controller started 1' 'HCI reset, NVDS interval 500 us' \
    'Found Loop0 service' 'Encrypted link level 2' 'ATT MTU 65' 'Band rejected bad CRC' \
    'GET_INFO v7 firmware 0.12 flags 0x11 battery 60' 'RAW_INFO unavailable (NO_SENSOR)' \
    'LOG_INFO first 0 next 0' 'ECG refused while charging' 'SpO2 refused while charging' \
    'Invalid stream mask rejected' 'SET_TIME accepted' \
    'Streaming enabled' 'PASS encrypted Loop0 exchange' 'fault 0,'; do
    grep -Fq "$phase" "$tmp/console" || { echo "Missing $phase" >&2; exit 1; }
done
[[ $(grep -Fc 'Vitals notification battery 60 flags 0x11' "$tmp/console") -ge 2 ]] ||
    { echo 'Missing repeated vitals notifications' >&2; exit 1; }
for channel in 37 38 39; do
    grep -F "BLE Tx ch=$channel phy=1M from=controller.radio len=33 " "$tmp/frames" |
        grep -F '02 01 06 11 07 31 6E 6F 6D 6D 6F 63 30 70 6F 6F 6C 01 00 50 4C' >/dev/null ||
        { echo "Missing Loop0 advertisement on $channel" >&2; exit 1; }
done
echo "BLE trace SHA-256 $(shasum -a 256 <"$tmp/frames" | cut -d' ' -f1)"
echo 'PASS encrypted Loop0 stream via Zephyr controller. Sensor fault and raw log unavailable.'
