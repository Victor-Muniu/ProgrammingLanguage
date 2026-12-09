#!/usr/bin/env bash
# Kodi test suite.
#   tests/run/*.kodi     compiled and run; stdout must equal *.expected.
#                        `// expect-runtime-error: msg` => must exit 70 with msg on stderr.
#                        Generated C must also compile warning-free under -Wall -Wextra -Werror.
#   tests/errors/*.kodi  must fail to compile with the `// expect-error:` message.
#   examples/*.kodi      must compile; kenya_paye is differentially tested against
#                        tests/reference_paye.py.
set -uo pipefail
cd "$(dirname "$0")/.."

KODIC=build/kodic
CC=${CC:-cc}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
export NO_COLOR=1

pass=0
fail=0
ok()   { pass=$((pass + 1)); printf '  \033[32mPASS\033[0m %s\n' "$1"; }
bad()  { fail=$((fail + 1)); printf '  \033[31mFAIL\033[0m %s\n' "$1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/       /'; }

echo "== run tests"
for src in tests/run/*.kodi; do
    name=$(basename "$src" .kodi)
    exe="$OUT/$name"
    if ! err=$($KODIC "$src" -o "$exe" 2>&1); then bad "$name (compile)" "$err"; continue; fi

    $KODIC --emit-c "$src" -o "$OUT/$name.c" 2>/dev/null
    if ! err=$($CC -std=c11 -Wall -Wextra -Werror -Wno-unused-function -c "$OUT/$name.c" -o "$OUT/$name.o" 2>&1); then
        bad "$name (generated C is not warning-clean)" "$err"; continue
    fi

    actual=$("$exe" 2>"$OUT/stderr"); status=$?
    want_rt=$(sed -n 's|^// expect-runtime-error: ||p' "$src")
    if [ -n "$want_rt" ]; then
        if [ $status -ne 70 ] || ! grep -qF "$want_rt" "$OUT/stderr"; then
            bad "$name" "expected runtime error '$want_rt' (exit 70), got exit $status: $(cat "$OUT/stderr")"; continue
        fi
    elif [ $status -ne 0 ]; then
        bad "$name" "exit status $status: $(cat "$OUT/stderr")"; continue
    fi
    if [ "$actual" != "$(cat "tests/run/$name.expected")" ]; then
        bad "$name" "$(diff <(printf '%s\n' "$actual") "tests/run/$name.expected")"; continue
    fi
    ok "$name"
done

echo "== compile-error tests"
for src in tests/errors/*.kodi; do
    name=$(basename "$src" .kodi)
    want=$(sed -n 's|^// expect-error: ||p' "$src")
    if err=$($KODIC --check "$src" 2>&1); then bad "$name" "compiled successfully, expected: $want"; continue; fi
    if ! grep -qF -- "$want" <<<"$err"; then bad "$name" "expected '$want', got:
$err"; continue; fi
    ok "$name"
done

echo "== examples"
for src in examples/*.kodi; do
    name=$(basename "$src" .kodi)
    if err=$($KODIC "$src" -o "$OUT/$name" 2>&1) && "$OUT/$name" >/dev/null; then ok "$name"; else bad "$name" "$err"; fi
done

echo "== differential test: kenya_paye vs Decimal reference"
if res=$(python3 tests/reference_paye.py "$OUT/kenya_paye" "${PAYE_CASES:-1000}"); then ok "$res"; else bad "paye" "$res"; fi

echo
echo "$pass passed, $fail failed"
[ $fail -eq 0 ]
