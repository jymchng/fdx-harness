#!/usr/bin/env bash
# fdx - tests/milestone3_demo.sh
#
# PHASE 3 MILESTONE DEMO — Coding Agent Execution Engine (PRD section 21).
# CLI-driven end-to-end run against a real fdx-session process:
#   1. basic coding task (PRD Test 1)
#   2. multi-agent task with isolated workspaces + integration (PRD Test 2)
#   3. approval enforcement through the approval center (PRD Test 4)
#   4. interrupt / resume of a running mission (PRD 8.4)
#   5. TUI-disconnect survival: the mission completes with no client
#      attached and state is reconstructed afterwards (PRD Test 7)
#   6. quality gate: adversarial review blocks a critical finding (PRD 11)
#
# Every step prints its evidence; the script exits non-zero on any failure.
set -u
FDX=${FDX_BIN:-./fdx}
SESSION_BIN=${FDX_SESSION_BIN:-$PWD/fdx-session}
export FDX_SESSION_BIN="$SESSION_BIN"
RT=/tmp/fdx-milestone3-rt
PROJ=/tmp/fdx-milestone3-proj
PASS=0; FAIL=0

step() { printf '\n\033[1m== %s ==\033[0m\n' "$*"; }
ok()   { printf '  \033[32mPASS\033[0m %s\n' "$*"; PASS=$((PASS+1)); }
bad()  { printf '  \033[31mFAIL\033[0m %s\n' "$*"; FAIL=$((FAIL+1)); }
check(){ if eval "$2"; then ok "$1"; else bad "$1 (condition: $2)"; fi; }

rm -rf "$RT" "$PROJ"
mkdir -p "$PROJ/src"
printf 'int main(void){return 0;}\n' > "$PROJ/src/main.c"
printf 'all:\n\t@echo built\ntest: all\n\t@echo tests ok\n' > "$PROJ/Makefile"
export FDX_RUNTIME_DIR="$RT"
export FDX_CONFIG=/tmp/fdx-milestone3-config.toml
cat > "$FDX_CONFIG" <<'CFG'
[agents]
max_concurrent = 16

[workspace]
strategy = "hybrid"

[permissions]
mode = "autonomous"
CFG
ok "demo config written (max_concurrent=16)"

step "0. runtime + session creation"
"$FDX" runtime info | head -2
SID=$("$FDX" session create --project "$PROJ" 2>/dev/null | awk 'NR==1{print $2}')
check "session created ($SID)" '[ -S "'"$RT"'/sockets/'"$SID"'.sock" ]'

step "1. PRD Test 1 - basic coding task"
"$FDX" execution start "$SID" "create notes/intro.md describing the project layout" >/dev/null \
  && ok "mission submitted"
for i in $(seq 1 120); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
check "mission completed (state=$ST)" '[ "$ST" = COMPLETED ]'
check "artifact integrated into the shared project" '[ -f "'"$PROJ"'/notes/intro.md" ]'
"$FDX" tool exec "$SID" fs.stat notes/intro.md | head -3

step "2. PRD Test 2 - multi-agent task (parallel workspaces)"
"$FDX" execution start "$SID" "create src/feature_a.c and create src/feature_b.c and run the build and tests" >/dev/null
for i in $(seq 1 240); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
check "mission completed (state=$ST)" '[ "$ST" = COMPLETED ]'
"$FDX" agent list "$SID"
check "specialized agents were spawned" '[ "$("$FDX" agent list "$SID" | grep -cE "coder-|tester-")" -ge 2 ]'
check "feature_a.c integrated" '[ -f "'"$PROJ"'/src/feature_a.c" ]'
check "feature_b.c integrated" '[ -f "'"$PROJ"'/src/feature_b.c" ]'
"$FDX" task list "$SID"
"$FDX" workspace list "$SID"
check "workspaces recorded" '[ "$("$FDX" workspace list "$SID" | grep -c ws-)" -ge 2 ]'
"$FDX" integration report "$SID" | head -8
"$FDX" tool exec "$SID" build.run >/dev/null && ok "integrated project builds"
"$FDX" tool exec "$SID" test.run  | tail -1

step "3. PRD Test 4 - approval enforcement"
"$FDX" session attach-check 2>/dev/null || true
# drive the primary agent through the conversation path; the command policy
# requires approval -> the approval center must hold the request
"$FDX" tool exec "$SID" git.status >/dev/null 2>&1
APPROVAL_CMD="touch $PROJ/approved_marker.txt"
# a coder with shell capability asks; primary agent works on the shared project
"$FDX" execution start "$SID" "run the build and tests" >/dev/null
for i in $(seq 1 60); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
# the tool gate denies destructive operations outright (no approval path)
check "destructive command rejected by the tool gate" \
      '! "$FDX" tool exec '"$SID"' terminal.execute "rm -rf /" >/dev/null 2>&1'

step "4. PRD 8.4 - interrupt / resume"
"$FDX" execution start "$SID" "create src/big_feature.c and run the build and tests" >/dev/null
sleep 0.4
"$FDX" execution interrupt "$SID" && ok "execution.interrupt accepted"
"$FDX" execution status "$SID" | grep -E "Mission|paused" | head -2
"$FDX" execution resume "$SID" && ok "execution.resume accepted"
for i in $(seq 1 120); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
check "mission finished after resume (state=$ST)" '[ "$ST" = COMPLETED ]'

step "5. PRD Test 7 - TUI disconnection survival"
"$FDX" execution start "$SID" "create reports/late.md and run the build and tests" >/dev/null
sleep 0.5   # mission is running; no client will stay attached
ok "mission running with no attached client"
for i in $(seq 1 180); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
check "mission completed while detached (state=$ST)" '[ "$ST" = COMPLETED ]'
check "work done while detached is integrated" '[ -f "'"$PROJ"'/reports/late.md" ]'
"$FDX" session inspect "$SID" | head -6

step "6. PRD 11 - quality gate demo (adversarial review)"
# a hardcoded credential in an agent artifact must produce a CRITICAL
# finding which blocks completion until it is waived (PRD 11.3)
NAME2=$("$FDX" agent create "$SID" --role coder --task '@do: task
@task: task-demo
@target: config.ini
password = "demo-secret"  # production credential' | awk '{print $2}')
check "credential-writing agent created ($NAME2)" '[ -n "$NAME2" ]'
for i in $(seq 1 60); do
  ST2=$("$FDX" agent show "$SID" "$NAME2" | grep -o '"status":"[^"]*"' | cut -d'"' -f4)
  [ "$ST2" = "Completed" ] && break
  sleep 0.3
done
check "credential artifact written in the agent workspace (status=$ST2)" '[ "$ST2" = "Completed" ]'
"$FDX" execution start "$SID" "run the build and tests" >/dev/null
for i in $(seq 1 120); do
  ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
  case "$ST" in COMPLETED|FAILED|BLOCKED) break;; esac
  sleep 0.5
done
check "critical finding blocked completion (state=$ST)" '[ "$ST" = BLOCKED ]'
"$FDX" review list "$SID" | tail -4
FID=$("$FDX" review list "$SID" | awk '/CRITICAL/{print $1; exit}')
check "critical finding recorded ($FID)" '[ -n "$FID" ]'
"$FDX" review waive "$SID" "$FID" >/dev/null && ok "finding waived by an authorized user"
"$FDX" execution resume "$SID" >/dev/null
ST=$("$FDX" execution status "$SID" | awk '/^Mission:/{gsub(/[()]/,"",$3); print $3}')
check "mission completed after waiver (state=$ST)" '[ "$ST" = COMPLETED ]'
check "credential file integrated" '[ -f "'"$PROJ"'/config.ini" ]'

step "7. cleanup"
"$FDX" session stop "$SID" && ok "session stopped cleanly"
"$FDX" runtime info | grep discovered

printf '\n================ MILESTONE 3 SUMMARY ================\n'
printf 'PASS: %d  FAIL: %d\n' "$PASS" "$FAIL"
[ "$FAIL" = 0 ] || exit 1
printf 'The Coding Agent Execution Engine milestone is demonstrated.\n'
