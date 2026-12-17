#!/usr/bin/env bash
# Compiles the pure-Java classes and runs ShellTests against a synthetic ISO (no game data).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="$(mktemp -d)"
JAVAC=(javac)
command -v javac > /dev/null || JAVAC=(java -m jdk.compiler/com.sun.tools.javac.Main)
python3 - "$out/synth.iso" <<'PY'
import sys
sys.path.insert(0, "profiles/type0/tests")
import test_iso_inspect as t
files = {"PSP_GAME/PARAM.SFO": t.make_sfo({"DISC_ID": "TEST00000", "TITLE": "Synthetic"}),
         "PSP_GAME/BOOT.BIN": b"~PSPxxxx", "UMD_DATA.BIN": b"TEST-00000|0000000000|0001|G"}
open(sys.argv[1], "wb").write(t.build_iso(files))
PY
"${JAVAC[@]}" -d "$out/classes" "$here/../java/app/type0/shell/IsoProbe.java" \
    "$here/../java/app/type0/shell/WatchdogLogic.java" "$here/../java/app/type0/shell/Logger.java" \
    "$here/java/app/type0/shell/ShellTests.java"
java -cp "$out/classes" app.type0.shell.ShellTests "$out/synth.iso"
