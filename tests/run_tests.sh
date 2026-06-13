#!/usr/bin/env bash
set -euo pipefail

STACKOC="./stackoc"
PASS=0; FAIL=0

pass() { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1 — $2"; FAIL=$((FAIL+1)); }

# ---------------------------------------------------------------- helpers
compile_run() {
    local src="$1" input="$2" expected="$3"
    local bin="/tmp/_stk_test_$$"
    if ! "$STACKOC" "$src" -o "$bin" 2>/dev/null; then
        fail "$src" "compile failed"
        return
    fi
    local got
    got=$(echo "$input" | "$bin" 2>/dev/null || true)
    rm -f "$bin"
    if echo "$got" | grep -qF "$expected"; then
        pass "$src ($expected)"
    else
        fail "$src" "expected '$expected' in output, got: $got"
    fi
}

compile_error() {
    local src="$1" pattern="$2"
    local tmp=$(mktemp /tmp/stk_neg_XXXXXX.stk)
    cat > "$tmp" <<'STKSRC'
STKSRC
    # Use argument directly
    local err
    err=$("$STACKOC" "$src" -o /tmp/_neg_out 2>&1 || true)
    rm -f /tmp/_neg_out
    if echo "$err" | grep -qi "$pattern"; then
        pass "neg: $pattern"
    else
        fail "neg: $pattern" "error message was: $err"
    fi
    rm -f "$tmp"
}

neg_inline() {
    local label="$1" code="$2" pattern="$3"
    local tmp=$(mktemp /tmp/stk_neg_XXXXXX.stk)
    printf '%s\n' "$code" > "$tmp"
    local err
    err=$("$STACKOC" "$tmp" -o /tmp/_neg_out -S 2>&1 || true)
    rm -f /tmp/_neg_out "$tmp"
    if echo "$err" | grep -qi "$pattern"; then
        pass "neg: $label"
    else
        fail "neg: $label" "expected '$pattern' in: $err"
    fi
}

echo "=== Stacko compiler tests ==="
echo ""

# ---------------------------------------------------------------- codegen-only checks (no nasm needed)
echo "--- Assembly generation (no nasm needed) ---"
for f in fibonacci.stk bubble_sort.stk bank_simulation.stk student_grade_calculator.stk matrix_row_sum.stk; do
    if "$STACKOC" "$f" -o /tmp/_stk_asm_test -S 2>/dev/null; then
        pass "$f generates assembly"
    else
        fail "$f generates assembly" "codegen failed"
    fi
done

# ---------------------------------------------------------------- negative tests
echo ""
echo "--- Negative tests ---"

neg_inline "missing \$\$" \
    'var x : int' \
    'unexpected end of file'

neg_inline "tokens after \$\$" \
    'var x : int
$$
var y : int' \
    'unreachable code'

neg_inline "@ in declaration" \
    ': bad (@a) ~
    a .
;
$$' \
    'not allowed in a word declaration'

neg_inline "parameter missing type" \
    ': bad (a) ~
    a .
;
$$' \
    'missing type'

neg_inline "float codegen" \
    'var f : float = 3.14
f .
$$' \
    'not yet implemented'

# ---------------------------------------------------------------- end-to-end (requires nasm + ld)
if command -v nasm &>/dev/null && command -v ld &>/dev/null; then
    echo ""
    echo "--- End-to-end (nasm + ld available) ---"

    compile_run fibonacci.stk "8" "0"            # first fib is 0
    compile_run fibonacci.stk "1" "0"            # single fib

    compile_run student_grade_calculator.stk \
        "$(printf '90\n80\n70\n60\n50\n')" "Grade"

    compile_run matrix_row_sum.stk \
        "$(printf '1\n2\n3\n4\n5\n6\n7\n8\n9\n')" "sum"

    # bubble sort: enter 5 3 1 4 2, expect 1 in output (smallest)
    compile_run bubble_sort.stk \
        "$(printf '5\n3\n1\n4\n2\n')" "1"

    # bank: check balance (choice 3 then 4)
    compile_run bank_simulation.stk \
        "$(printf '3\n4\n')" "1000"
else
    echo ""
    echo "--- End-to-end skipped (nasm not found — install with: sudo dnf install nasm) ---"
fi

# ---------------------------------------------------------------- summary
echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
