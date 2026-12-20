#!/usr/bin/env bash
# Builds the native AirPlay layer for the host and runs the tests.
# Needs: a C compiler and python3.
set -euo pipefail
cd "$(dirname "$0")"
SRC=../app/src/main/cpp
OUT=${OUT:-build}
mkdir -p "$OUT"

python3 - "$OUT/from_python.bplist" <<'PY'
import plistlib, sys
d = {"timingPort": 50123, "ekey": bytes(range(72)), "eiv": bytes(16),
     "streams": [{"type": 110, "streamConnectionID": 2**63 + 5}], "name": "Caf\u00e9"}
open(sys.argv[1], "wb").write(plistlib.dumps(d, fmt=plistlib.FMT_BINARY))
PY

${CC:-cc} -std=gnu11 -O1 -g -fwrapv -fsanitize=address,undefined -fno-sanitize=shift -fno-omit-frame-pointer \
  -DNDEBUG -DAES128=1 -DECB=1 -DCBC=1 -DCTR=0 \
  -I"$SRC/airplay" -I"$SRC/airplay/playfair" -I"$SRC/airplay/llhttp" \
  -Wall -Wno-unused-variable -Wno-unused-function -Wno-sign-compare -Wno-pointer-sign \
  -Wno-unused-but-set-variable -Wno-missing-braces \
  test_native.c "$SRC"/airplay/*.c "$SRC"/airplay/playfair/*.c "$SRC"/airplay/llhttp/*.c \
  "$SRC"/third_party/ed25519/*.c "$SRC"/third_party/aes/aes.c \
  "$SRC"/third_party/curve25519/curve25519-donna.c "$SRC"/third_party/alac/alac.c \
  -lpthread -lm -o "$OUT/test_native"

"$OUT/test_native" "$OUT/from_c.bplist" "$OUT/from_python.bplist"

python3 - "$OUT/from_c.bplist" <<'PY'
import plistlib, sys
d = plistlib.loads(open(sys.argv[1], "rb").read())
assert d["name"] == "Fire TV Mirror", d["name"]
assert d["unicode"] == "Caf\u00e9 \u2713"
assert d["features"] == 0x5A7FFEE6
assert d["big"] == 0x1122334455667788
assert d["flag"] is True
assert abs(d["rate"] - 1/60) < 1e-12
assert d["data"] == bytes(i & 0xFF for i in range(300))
assert [s["type"] for s in d["streams"]] == list(range(20))
print("  ok   Python plistlib reads the C bplist output")
PY
