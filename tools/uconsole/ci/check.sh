#!/usr/bin/env bash
# Compile the drivers and run the host tests that need no Apple files. Downloads Raspberry Pi's device trees.
# Usage: check.sh UPSTREAM_CHECKOUT     (run from the root of the merged tree)
#
# Some of upstream's tests need a certain compiler or processor. A test counts as broken by the
# uConsole port only if it fails here and passes in the untouched upstream checkout.
# On Linux, run linux.sh first.
set -uo pipefail

upstream=$(cd "$1" && pwd) || exit 2
here=$PWD
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT
export ASAN_OPTIONS=detect_leaks=0   # as on macOS

if ! python3 "$here/tools/uconsole/linux/inputs.py" firmware "$logs/inputs" > "$logs/inputs.log" 2>&1; then
    echo "FAILED: cannot download the device trees"
    tail -5 "$logs/inputs.log"
    exit 1
fi
export PECTIN_INPUTS=$logs/inputs

compile() {
    (cd "$1" && python3 kernel/interfaces/build.py --compile-only --synthetic-kpi --build-dir build/ci) \
        > "$logs/$2.compile" 2>&1
}
compile "$upstream" upstream & upstream_build=$!
if ! compile "$here" merged; then
    echo "FAILED: the merged drivers do not compile"
    tail -40 "$logs/merged.compile"
    exit 1
fi
wait "$upstream_build" || echo "note: upstream does not compile here either"

# One test, in the checkout $1, with logs named $2.
one_test() {
    cd "$1" || return 0
    case $3 in
        run_*) sh "tests/drivers/$3.sh" "$1/build/ci" "$PECTIN_INPUTS/firmware/bcm2712-rpi-5-b.dtb" ;;
        cpu_entry) python3 tests/cpu/run.py ;;
        wifi_host) bash tests/wifi.sh ;;
        *) python3 -m unittest discover -s tests -p "$3.py" ;;
    esac > "$logs/$2.$3.log" 2>&1 < /dev/null && touch "$logs/$2.$3.ok"
    return 0
}
export -f one_test
export logs

run_tests() {
    { find "$1/tests/drivers" -name 'run_*.sh' -exec basename {} .sh \;
      find "$1/tests" -maxdepth 1 -name 'test_*.py' -exec basename {} .py \;
      echo wifi_host; } | sort |
        xargs -P 3 -n 1 bash -c 'one_test "$0" "$1" "$2"' "$1" "$2"
    one_test "$1" "$2" cpu_entry # alone, because its emulated CPUs need the real ones
}
run_tests "$here" merged
run_tests "$upstream" upstream

broken=0 skipped=() passed=0
for log in "$logs"/merged.*_*.log; do
    test=$(basename "$log" .log); test=${test#merged.}
    if [[ -e "$logs/merged.$test.ok" ]]; then
        passed=$((passed + 1))
    elif [[ -e "$logs/upstream.$test.ok" || ! -e "$logs/upstream.$test.log" ]]; then
        broken=1
        echo "FAILED: $test"
        tail -15 "$log"
    else
        skipped+=("$test")
    fi
done
echo "tests: $passed passed"
echo "not checked, they fail in upstream too: ${skipped[*]:-none}"
for test in ${skipped[@]+"${skipped[@]}"}; do
    echo "--- $test"
    tail -5 "$logs/merged.$test.log"
done
# With nearly everything failing on both sides, the comparison says nothing.
(( passed >= 45 )) || { echo "FAILED: too few tests ran"; broken=1; }
exit "$broken"
