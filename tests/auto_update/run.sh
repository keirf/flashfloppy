#!/bin/sh
# Run the real bootloader and main firmware (STM32F105) in a CPU emulator, with
# flash memory and USB drive simulated, to test auto update.
# Needs: pip install crcmod intelhex unicorn pyelftools
# Usage: tests/auto_update/run.sh [<work folder>]
set -e
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../.." && pwd)
WORK=${1:-$root/out/auto_update}; export WORK
rm -rf "$WORK/stock" "$WORK/v1" "$WORK/v2"; rm -f "$WORK"/*.upd
build() { # <folder> <commit> <version>
    mkdir -p "$WORK/$1"; git -C "$root" archive "$2" | tar -x -C "$WORK/$1"
    # Newer compilers warn about code that we did not touch
    sed -i.bak 's/-Werror/-Wno-error/' "$WORK/$1/Rules.mk"
    make -C "$WORK/$1" -j4 prod-stm32f105 VER="$3" >"$WORK/$1.log" 2>&1 ||
        { tail -20 "$WORK/$1.log"; return 1; }
    for t in shugart bl_update; do
        python3 "$WORK/$1/scripts/mk_update.py" new "$WORK/$1-$t.upd" \
            "$WORK/$1/out/stm32f105/prod/$t/target.bin" stm32f105 >/dev/null
    done
}
build stock v3.44 3.44 & a=$!
build v1 HEAD v1 & b=$!
build v2 HEAD v2 & c=$!
wait $a; wait $b; wait $c
cd "$here"; export PYTHONDONTWRITEBYTECODE=1
python3 test_scenarios.py; python3 test_power_cut.py; python3 test_first_install.py
echo "All auto update tests passed"
