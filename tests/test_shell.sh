#!/usr/bin/env bash
# Tests for minish. Each case runs the built shell and compares its output,
# its exit status, or both. Run with: ./tests/test_shell.sh
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/minish"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

pass=0
fail=0

ok() { pass=$((pass + 1)); printf 'ok   %s\n' "$1"; }
no() {
    fail=$((fail + 1))
    printf 'FAIL %s\n' "$1"
    printf '     expected: %q\n' "$2"
    printf '     actual:   %q\n' "$3"
}

# check_out <name> <expected> <command-line>
check_out() {
    local name="$1" want="$2" line="$3" got
    got="$("$BIN" -c "$line" 2>/dev/null)"
    if [ "$got" = "$want" ]; then ok "$name"; else no "$name" "$want" "$got"; fi
}

# check_status <name> <expected> <command-line>
check_status() {
    local name="$1" want="$2" line="$3" got
    "$BIN" -c "$line" >/dev/null 2>&1
    got=$?
    if [ "$got" = "$want" ]; then ok "$name"; else no "$name" "$want" "$got"; fi
}

# check_stderr <name> <substring> <command-line>
check_stderr() {
    local name="$1" want="$2" line="$3" got
    got="$("$BIN" -c "$line" 2>&1 >/dev/null)"
    case "$got" in
        *"$want"*) ok "$name" ;;
        *) no "$name" "*$want*" "$got" ;;
    esac
}

echo "== echo and quoting =="
check_out "echo prints its arguments" "hello world" 'echo hello world'
check_out "echo keeps spaces inside double quotes" "a  b" 'echo "a  b"'
check_out "echo of an empty argument" "" 'echo ""'
check_out "multiple spaces between words collapse" "a b" 'echo a     b'
check_out "a comment is ignored" "hi" 'echo hi # this is ignored'

echo "== pipes =="
check_out "two stage pipe" "HI" 'echo hi | tr a-z A-Z'
check_out "three stage pipe" "a" 'printf "b\na\n" | sort | head -1'
check_status "pipe status reflects the last command" 1 'true | false'

echo "== redirection =="
"$BIN" -c "echo first > $TMP/out.txt"
if [ "$(cat "$TMP/out.txt")" = "first" ]; then ok "output redirect writes a file"; else no "output redirect writes a file" "first" "$(cat "$TMP/out.txt")"; fi

"$BIN" -c "echo second >> $TMP/out.txt"
if [ "$(cat "$TMP/out.txt")" = "$(printf 'first\nsecond')" ]; then ok "append adds a line"; else no "append adds a line" "first/second" "$(cat "$TMP/out.txt")"; fi

printf 'from the file\n' > "$TMP/in.txt"
check_out "input redirect feeds stdin" "from the file" "cat < $TMP/in.txt"
"$BIN" -c "echo piped | cat > $TMP/pipe.txt"
if [ "$(cat "$TMP/pipe.txt")" = "piped" ]; then ok "redirect wins over a pipe"; else no "redirect wins over a pipe" "piped" "$(cat "$TMP/pipe.txt")"; fi

echo "== builtins =="
check_out "pwd prints the working directory" "$(pwd)" 'pwd'
check_status "cd into a missing directory fails" 1 'cd /no/such/directory'
check_stderr "cd reports the failure" "cd:" 'cd /no/such/directory'
check_out "help mentions builtins" "1" 'help | grep -c builtins'

echo "== interactive loop over stdin =="
out="$(printf 'cd %s\npwd\nexit\n' "$TMP" | "$BIN" 2>/dev/null)"
if [ "$out" = "$TMP" ]; then ok "cd then pwd in one session"; else no "cd then pwd in one session" "$TMP" "$out"; fi

out="$(printf 'false\nstatus\nexit\n' | "$BIN" 2>/dev/null)"
if [ "$out" = "1" ]; then ok "status reports the previous exit code"; else no "status reports the previous exit code" "1" "$out"; fi

printf 'exit 7\n' | "$BIN" >/dev/null 2>&1
code=$?
if [ "$code" -eq 7 ]; then ok "exit sets the shell's status"; else no "exit sets the shell's status" "7" "$code"; fi

echo "== errors =="
check_status "unknown command exits 127" 127 'definitely-not-a-command'
check_stderr "unknown command says so" "not found" 'definitely-not-a-command'
check_status "syntax error exits 2" 2 '| cat'
check_stderr "leading pipe is a syntax error" "empty command" '| cat'
check_stderr "unterminated quote is a syntax error" "unterminated quote" 'echo "abc'
check_stderr "&& is refused by name" "not supported" 'echo a && echo b'
check_stderr "trailing pipe is a syntax error" "trailing" 'echo hi |'

echo "== background =="
out="$("$BIN" -c 'sleep 0.05 &' 2>/dev/null)"
case "$out" in
    "[1] "*) ok "background prints a job line" ;;
    *) no "background prints a job line" "[1] <pid>" "$out" ;;
esac

echo
echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
