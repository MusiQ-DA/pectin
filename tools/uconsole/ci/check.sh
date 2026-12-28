#!/usr/bin/env bash
# Compile the drivers and run the host tests that need no Apple or firmware files.
# Usage: check.sh UPSTREAM_CHECKOUT     (run from the root of the merged tree)
#
# Some of upstream's tests need a device tree or a certain compiler. A test counts as broken
# by the uConsole port only if it fails here and passes in the untouched upstream checkout.
set -uo pipefail

upstream=$(cd "$1" && pwd) || exit 2
here=$PWD
logs=$(mktemp -d)
trap 'rm -rf "$logs"' EXIT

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
    cd "$1" && sh "tests/drivers/$3.sh" "$1/build/ci" "$1/missing.dtb" > "$logs/$2.$3.log" 2>&1 < /dev/null &&
        touch "$logs/$2.$3.ok"
    return 0
}
export -f one_test
export logs

run_tests() {
    find "$1/tests/drivers" -name 'run_*.sh' -exec basename {} .sh \; | sort |
        xargs -P 3 -n 1 bash -c 'one_test "$0" "$1" "$2"' "$1" "$2"
}
run_tests "$here" merged
run_tests "$upstream" upstream

broken=0 skipped=() passed=0
for log in "$logs"/merged.run_*.log; do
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
echo "driver tests: $passed passed"
echo "not checked, they fail in upstream too: ${skipped[*]:-none}"
# With nearly everything failing on both sides, the comparison says nothing.
(( passed >= 20 )) || { echo "FAILED: too few tests ran"; broken=1; }

python3 -m unittest discover -s tests -p 'test_*.py' > "$logs/python" 2>&1 || {
    echo "FAILED: Python tests"; tail -30 "$logs/python"; broken=1; }
tail -3 "$logs/python"
exit "$broken"
