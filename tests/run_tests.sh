#!/bin/bash
# Test runner for the stage-2 optimizer.
#
# Usage: tests/run_tests.sh          (from the repository root)
#
# What it checks:
#   1. build: CMake configure + build into build/ (BUILD_DIR overridable)
#   2. for each SIR input: ./stage2 ssa < in > out1  (identity for now),
#      then ./stage2 ssa < out1 > out2, and out1 must be byte-identical
#      to out2 (parser + printer are consistent, the pass is idempotent)
#   3. if the supplied compiler is usable (STELLA_IMAGE or the kit image):
#        - ./stella ir-check on every output
#        - ./stella ir-run / ir-run-source on the examples (behavior check)
#
# Docker-dependent tests are skipped with a notice when the compiler image
# is unavailable. Set STELLA_IMAGE to select the image explicitly.

set -euuo pipefail

REPO_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
KIT="$REPO_ROOT/stage-2/stage-2"
STELLA="$KIT/stella"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build}"
TMP="$BUILD_DIR/smoke"

STELLA_IMAGE="${STELLA_IMAGE:-fizruk/stella@sha256:f112c0c2e9d48d5860ecf6ccd1873ce86ff9deb3b714a858a2fbc90753b9de1b}"

passed=0
failed=0

report() { # report <ok> <name>
  if [ "$1" -eq 0 ]; then
    passed=$((passed + 1)); echo "ok   - $2"
  else
    failed=$((failed + 1)); echo "FAIL - $2"
  fi
}

check() { # check <name> <expected exit> <cmd...>
  local name=$1 want=$2; shift 2
  "$@" >/dev/null 2>&1
  report "$([ $? -eq "$want" ] && echo 0 || echo 1)" "$name"
}

# --- 1. build -------------------------------------------------------------

cmake -S "$REPO_ROOT" -B "$BUILD_DIR" -G Ninja >/dev/null
cmake --build "$BUILD_DIR" >/dev/null
STAGE2="$REPO_ROOT/stage2"

# --- 2. roundtrip ---------------------------------------------------------

mkdir -p "$TMP"

roundtrip() { # roundtrip <name> <input.sir>
  local name=$1 input=$2
  local r=0
  "$STAGE2" ssa < "$input" > "$TMP/$name.1.sir" 2>/dev/null || r=1
  "$STAGE2" ssa < "$TMP/$name.1.sir" > "$TMP/$name.2.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.1.sir" "$TMP/$name.2.sir" || r=1
  report "$r" "roundtrip $name"
}

roundtrip swap    "$KIT/examples/swap.sir"
roundtrip runtime "$KIT/examples/runtime.sir"

if [ -f "$KIT/input.sir" ]; then
  roundtrip optimise "$KIT/input.sir"
else
  echo "skip - optimise (input.sir missing; generate with: ./stella compile-ir ...)"
fi

# --- 3. ssa conversion (CFG -> SSA) ----------------------------------------

ssa_convert() { # ssa_convert <name> <input.cfg.sir>
  local name=$1 input=$2
  local r=0
  cp -f "$input" "$TMP/$name.cfg.sir"
  "$STAGE2" ssa < "$input" > "$TMP/$name.ssa.sir" 2>/dev/null || r=1
  "$STAGE2" ssa < "$TMP/$name.ssa.sir" > "$TMP/$name.ssa.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.ssa.sir" "$TMP/$name.ssa.idem.sir" || r=1
  report "$r" "ssa convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  ssa_convert optimise "$KIT/input.sir"
fi
ssa_convert loop    "$REPO_ROOT/tests/fixtures/loop.cfg.sir"
ssa_convert nested  "$REPO_ROOT/tests/fixtures/nested.cfg.sir"
ssa_convert const   "$REPO_ROOT/tests/fixtures/const.cfg.sir"
ssa_convert cphi    "$REPO_ROOT/tests/fixtures/cphi.cfg.sir"
ssa_convert cse     "$REPO_ROOT/tests/fixtures/cse.cfg.sir"
ssa_convert merge3  "$REPO_ROOT/tests/fixtures/merge3.cfg.sir"

# --- 3b. sccp conversion (SSA -> SSA) ---------------------------------------

sccp_convert() { # sccp_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" sccp < "$TMP/$name.ssa.sir" > "$TMP/$name.sccp.sir" 2>/dev/null || r=1
  "$STAGE2" sccp < "$TMP/$name.sccp.sir" > "$TMP/$name.sccp.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.sccp.sir" "$TMP/$name.sccp.idem.sir" || r=1
  report "$r" "sccp convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  sccp_convert optimise
fi
sccp_convert loop
sccp_convert nested
sccp_convert const
sccp_convert cphi
sccp_convert cse
sccp_convert merge3

# Constant folding must not invent values outside the i64 range: an
# overflowing add and the min/-1 division survive SCCP unchanged.
edge_sccp() {
  local r=0
  cp "$REPO_ROOT/tests/fixtures/edge.sir" "$TMP/edge.ssa.sir"
  "$STAGE2" sccp < "$TMP/edge.ssa.sir" > "$TMP/edge.sccp.sir" 2>/dev/null || r=1
  "$STAGE2" sccp < "$TMP/edge.sccp.sir" > "$TMP/edge.sccp.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/edge.sccp.sir" "$TMP/edge.sccp.idem.sir" || r=1
  grep -q 'add(9223372036854775807, 1)' "$TMP/edge.sccp.sir" || r=1
  grep -q 'div(-9223372036854775808, -1)' "$TMP/edge.sccp.sir" || r=1
  report "$r" "sccp i64 bounds edge"
}
edge_sccp

# --- 3c. dce conversion (SSA -> SSA), plain and after sccp -------------------

dce_convert() { # dce_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" dce < "$TMP/$name.ssa.sir" > "$TMP/$name.dce.sir" 2>/dev/null || r=1
  "$STAGE2" dce < "$TMP/$name.dce.sir" > "$TMP/$name.dce.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.dce.sir" "$TMP/$name.dce.idem.sir" || r=1
  report "$r" "dce convert+idempotent $name"
}

sccp_dce_convert() { # sccp_dce_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" sccp < "$TMP/$name.ssa.sir" 2>/dev/null \
    | "$STAGE2" dce > "$TMP/$name.sccp-dce.sir" 2>/dev/null || r=1
  "$STAGE2" dce < "$TMP/$name.sccp-dce.sir" > "$TMP/$name.sccp-dce.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.sccp-dce.sir" "$TMP/$name.sccp-dce.idem.sir" || r=1
  report "$r" "sccp+dce convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  dce_convert optimise
  sccp_dce_convert optimise
fi
dce_convert loop
dce_convert nested
dce_convert const
dce_convert cphi
dce_convert merge3
sccp_dce_convert loop
sccp_dce_convert nested
sccp_dce_convert const
sccp_dce_convert cphi
sccp_dce_convert merge3

# DCE must keep instructions that may trap (div/rem) even when dead, and drop
# pure dead ones: add(1, 2) disappears, div(6, 0) and rem(7, 0) survive.
deaddiv() {
  local r=0
  "$STAGE2" dce < "$REPO_ROOT/tests/fixtures/deaddiv.sir" > "$TMP/deaddiv.dce.sir" 2>/dev/null || r=1
  "$STAGE2" dce < "$TMP/deaddiv.dce.sir" > "$TMP/deaddiv.dce.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/deaddiv.dce.sir" "$TMP/deaddiv.dce.idem.sir" || r=1
  grep -q "div(6, 0)" "$TMP/deaddiv.dce.sir" || r=1
  grep -q "rem(7, 0)" "$TMP/deaddiv.dce.sir" || r=1
  if grep -q "add(1, 2)" "$TMP/deaddiv.dce.sir"; then r=1; fi
  report "$r" "dce conservatism deaddiv"
}
deaddiv

# A dead dependency cycle (phi <-> add with no live user) is removed
# entirely, while the live chain to the result survives.
deadcycle() {
  local r=0
  cp "$REPO_ROOT/tests/fixtures/deadcycle.sir" "$TMP/deadcycle.ssa.sir"
  "$STAGE2" dce < "$TMP/deadcycle.ssa.sir" > "$TMP/deadcycle.dce.sir" 2>/dev/null || r=1
  "$STAGE2" dce < "$TMP/deadcycle.dce.sir" > "$TMP/deadcycle.dce.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/deadcycle.dce.sir" "$TMP/deadcycle.dce.idem.sir" || r=1
  grep -q "%r: i64] = add(%x, 1)" "$TMP/deadcycle.dce.sir" || r=1
  if grep -q '= phi {' "$TMP/deadcycle.dce.sir"; then r=1; fi
  if grep -q '%b: i64] = add(%a, 1)' "$TMP/deadcycle.dce.sir"; then r=1; fi
  report "$r" "dce dead cycle deadcycle"
}
deadcycle

# --- 3d. cse conversion (SSA -> SSA), plain and after sccp -------------------

cse_convert() { # cse_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" cse < "$TMP/$name.ssa.sir" > "$TMP/$name.cse.sir" 2>/dev/null || r=1
  "$STAGE2" cse < "$TMP/$name.cse.sir" > "$TMP/$name.cse.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.cse.sir" "$TMP/$name.cse.idem.sir" || r=1
  report "$r" "cse convert+idempotent $name"
}

sccp_cse_convert() { # sccp_cse_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" sccp < "$TMP/$name.ssa.sir" 2>/dev/null \
    | "$STAGE2" cse > "$TMP/$name.sccp-cse.sir" 2>/dev/null || r=1
  "$STAGE2" cse < "$TMP/$name.sccp-cse.sir" > "$TMP/$name.sccp-cse.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.sccp-cse.sir" "$TMP/$name.sccp-cse.idem.sir" || r=1
  report "$r" "sccp+cse convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  cse_convert optimise
  sccp_cse_convert optimise
fi
cse_convert loop
cse_convert nested
cse_convert const
cse_convert cphi
cse_convert cse
cse_convert merge3
sccp_cse_convert loop
sccp_cse_convert nested
sccp_cse_convert const
sccp_cse_convert cphi
sccp_cse_convert cse
sccp_cse_convert merge3

# Equal expressions in sibling branches share no dominator: neither
# branch's mul may be replaced by a copy of the other's.
cse_branch() {
  local r=0
  cp "$REPO_ROOT/tests/fixtures/cse_branch.sir" "$TMP/cse_branch.ssa.sir"
  "$STAGE2" cse < "$TMP/cse_branch.ssa.sir" > "$TMP/cse_branch.cse.sir" 2>/dev/null || r=1
  [ "$(grep -c '= mul(%a, %b)' "$TMP/cse_branch.cse.sir")" -eq 2 ] || r=1
  if grep -q '= copy(%p)' "$TMP/cse_branch.cse.sir"; then r=1; fi
  report "$r" "cse sibling branches cse_branch"
}
cse_branch

# CSE must never merge side-effecting instructions: every call/run/runtime
# in the SSA input of the runtime example survives CSE unchanged.
cse_conservatism() {
  local r=0
  "$STAGE2" ssa < "$KIT/examples/runtime.sir" > "$TMP/rt.ssa.sir" 2>/dev/null || r=1
  "$STAGE2" cse < "$TMP/rt.ssa.sir" > "$TMP/rt.cse.sir" 2>/dev/null || r=1
  local a b
  a=$(grep -cE '= (runtime|run|call) ' "$TMP/rt.ssa.sir")
  b=$(grep -cE '= (runtime|run|call) ' "$TMP/rt.cse.sir")
  [ "$a" = "$b" ] || r=1
  report "$r" "cse conservatism runtime ($a side-effecting kept)"
}
cse_conservatism

# --- 3e. lower-cfg conversion (SSA -> CFG) ------------------------------------

lower_convert() { # lower_convert <name>  (requires $TMP/<name>.ssa.sir)
  local name=$1
  local r=0
  "$STAGE2" lower-cfg < "$TMP/$name.ssa.sir" > "$TMP/$name.lower.sir" 2>/dev/null || r=1
  "$STAGE2" lower-cfg < "$TMP/$name.lower.sir" > "$TMP/$name.lower.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.lower.sir" "$TMP/$name.lower.idem.sir" || r=1
  grep -q '^stella-ir 1 cfg ' "$TMP/$name.lower.sir" || r=1
  if grep -q '= phi {' "$TMP/$name.lower.sir"; then r=1; fi
  report "$r" "lower-cfg convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  lower_convert optimise
fi
lower_convert loop
lower_convert nested
lower_convert const
lower_convert cphi
lower_convert cse
lower_convert merge3

# The swap-cycle fixture: edge copies with mutually dependent sources must be
# sequentialized through a temporary, preserving the parallel assignment.
swapcyc() {
  local r=0
  "$STAGE2" lower-cfg < "$REPO_ROOT/tests/fixtures/swapcyc.sir" > "$TMP/swapcyc.lower.sir" 2>/dev/null || r=1
  "$STAGE2" lower-cfg < "$TMP/swapcyc.lower.sir" > "$TMP/swapcyc.lower.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/swapcyc.lower.sir" "$TMP/swapcyc.lower.idem.sir" || r=1
  grep -qE '\[%t[0-9]+: i64\] = copy\(%j\);' "$TMP/swapcyc.lower.sir" || r=1
  grep -q '\[%j: i64\] = copy(%i);' "$TMP/swapcyc.lower.sir" || r=1
  grep -qE '\[%i: i64\] = copy\(%t[0-9]+\);' "$TMP/swapcyc.lower.sir" || r=1
  if grep -q '= phi {' "$TMP/swapcyc.lower.sir"; then r=1; fi
  report "$r" "lower-cfg swap cycle swapcyc"
}
swapcyc

# --- 3f. pipeline (CFG -> SSA -> sccp/dce/cse -> CFG) -------------------------

pipeline_cfg() { # pipeline_cfg <name>  (requires $TMP/<name>.cfg.sir)
  local name=$1
  local r=0
  "$STAGE2" pipeline-cfg < "$TMP/$name.cfg.sir" > "$TMP/$name.pipeline.sir" 2>/dev/null || r=1
  # The output is CFG, so lowering it again is the identity and the printed
  # text must not change (a second pipeline run would restart SSA renaming).
  "$STAGE2" lower-cfg < "$TMP/$name.pipeline.sir" > "$TMP/$name.pipeline.idem.sir" 2>/dev/null || r=1
  cmp -s "$TMP/$name.pipeline.sir" "$TMP/$name.pipeline.idem.sir" || r=1
  grep -q '^stella-ir 1 cfg ' "$TMP/$name.pipeline.sir" || r=1
  if grep -q '= phi {' "$TMP/$name.pipeline.sir"; then r=1; fi
  report "$r" "pipeline-cfg convert+idempotent $name"
}

if [ -f "$KIT/input.sir" ]; then
  pipeline_cfg optimise
fi
pipeline_cfg loop
pipeline_cfg nested
pipeline_cfg const
pipeline_cfg cphi
pipeline_cfg cse
pipeline_cfg merge3

# --- 4. supplied compiler checks -------------------------------------------

if ! docker image inspect "$STELLA_IMAGE" >/dev/null 2>&1; then
  echo "skip - supplied compiler image not available (STELLA_IMAGE=$STELLA_IMAGE)"
  # Keep roundtrip results even if docker is missing.
else
  cd "$TMP"
  cp "$KIT/examples/swap.request.json" "$KIT/examples/runtime.request.json" .
  printf '{"entry":"sum","args":[{"i64":"5"}]}\n' > loop.request.json
  printf '{"entry":"find","args":[{"i64":"7"}]}\n' > nested.request.json
  printf '{"entry":"f","args":[{"i64":"7"}]}\n' > const.request.json
  printf '{"entry":"g","args":[{"i64":"1"}]}\n' > cphi.request.json
  printf '{"entry":"h","args":[{"i64":"3"},{"i64":"4"}]}\n' > cse.request.json
  printf '{"entry":"pick","args":[{"i64":"7"}]}\n' > merge3.request.json
  printf '{"entry":"pick","args":[{"i64":"3"}]}\n' > merge3.3.request.json
  printf '{"entry":"pick","args":[{"i64":"20"}]}\n' > merge3.20.request.json
  printf '{"entry":"f","args":[{"i64":"5"}]}\n' > deadcycle.request.json
  printf '{"entry":"g","args":[{"i64":"3"},{"i64":"4"}]}\n' > cse_branch.request.json
  printf '{"entry":"f","args":[{"i64":"0"}]}\n' > edge.request.json

  check "ir-check swap"    0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check swap.1.sir
  check "ir-check runtime" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check runtime.1.sir

  want_swap='{"events":[],"result":{"i64":"-5"}}'
  got_swap=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run swap.1.sir --request swap.request.json)
  report "$([ "$got_swap" = "$want_swap" ] && echo 0 || echo 1)" "behavior swap ($got_swap)"

  got_rt=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run runtime.1.sir --request runtime.request.json)
  report "$(echo "$got_rt" | grep -q '"i64":"16"' && echo 0 || echo 1)" "behavior runtime ($got_rt)"

  if [ -f "$KIT/input.sir" ]; then
    cp "$KIT/input.interface.json" "$KIT/examples/optimise.request.json" .
    check "ir-check optimise"    0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.1.sir
    check "behavior optimise"    0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.1.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  # SSA outputs: structural validity and unchanged behavior.
  if [ -f "$KIT/input.sir" ]; then
    check "ir-check optimise.ssa" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.ssa.sir
    check "behavior optimise.ssa" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.ssa.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  printf '{"entry":"sum","args":[{"i64":"5"}]}\n' > loop.request.json
  printf '{"entry":"find","args":[{"i64":"7"}]}\n' > nested.request.json

  check "ir-check loop.cfg"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.cfg.sir
  check "behavior loop.cfg"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run loop.cfg.sir --request loop.request.json
  check "ir-check loop.ssa"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.ssa.sir
  check "behavior loop.ssa"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run loop.ssa.sir --request loop.request.json
  check "ir-check nested.cfg" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.cfg.sir
  check "behavior nested.cfg" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run nested.cfg.sir --request nested.request.json
  check "ir-check nested.ssa" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.ssa.sir
  check "behavior nested.ssa" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run nested.ssa.sir --request nested.request.json

  # SCCP outputs: structural validity and unchanged behavior.
  if [ -f "$KIT/input.sir" ]; then
    check "ir-check optimise.sccp" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.sccp.sir
    check "behavior optimise.sccp" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.sccp.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  printf '{"entry":"f","args":[{"i64":"7"}]}\n' > const.request.json
  printf '{"entry":"g","args":[{"i64":"1"}]}\n' > cphi.request.json

  check "ir-check loop.sccp"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.sccp.sir
  check "ir-check nested.sccp" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.sccp.sir
  check "ir-check const.sccp"  0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check const.sccp.sir
  check "ir-check cphi.sccp"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cphi.sccp.sir
  check "ir-check merge3.sccp" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check merge3.sccp.sir

  for pair in \
      "loop.cfg.sir loop.sccp.sir loop.request.json" \
      "nested.cfg.sir nested.sccp.sir nested.request.json" \
      "const.cfg.sir const.sccp.sir const.request.json" \
      "cphi.cfg.sir cphi.sccp.sir cphi.request.json" \
      "merge3.cfg.sir merge3.sccp.sir merge3.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # DCE outputs: structural validity and unchanged behavior.
  if [ -f "$KIT/input.sir" ]; then
    check "ir-check optimise.dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.dce.sir
    check "behavior optimise.dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.dce.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  check "ir-check loop.dce"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.dce.sir
  check "ir-check nested.dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.dce.sir
  check "ir-check const.dce"  0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check const.dce.sir
  check "ir-check cphi.dce"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cphi.dce.sir
  check "ir-check merge3.dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check merge3.dce.sir

  for pair in \
      "loop.cfg.sir loop.dce.sir loop.request.json" \
      "nested.cfg.sir nested.dce.sir nested.request.json" \
      "const.cfg.sir const.dce.sir const.request.json" \
      "cphi.cfg.sir cphi.dce.sir cphi.request.json" \
      "merge3.cfg.sir merge3.dce.sir merge3.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # sccp followed by dce: the combined pipeline stays correct.
  if [ -f "$KIT/input.sir" ]; then
    check "ir-check optimise.sccp-dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.sccp-dce.sir
    check "behavior optimise.sccp-dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.sccp-dce.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  check "ir-check loop.sccp-dce"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.sccp-dce.sir
  check "ir-check nested.sccp-dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.sccp-dce.sir
  check "ir-check const.sccp-dce"  0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check const.sccp-dce.sir
  check "ir-check cphi.sccp-dce"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cphi.sccp-dce.sir

  for pair in \
      "loop.cfg.sir loop.sccp-dce.sir loop.request.json" \
      "nested.cfg.sir nested.sccp-dce.sir nested.request.json" \
      "const.cfg.sir const.sccp-dce.sir const.request.json" \
      "cphi.cfg.sir cphi.sccp-dce.sir cphi.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # CSE outputs: structural validity and unchanged behavior.
  if [ -f "$KIT/input.sir" ]; then
    check "ir-check optimise.cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.cse.sir
    check "behavior optimise.cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.cse.sir \
      --interface input.interface.json --request optimise.request.json
    check "ir-check optimise.sccp-cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check optimise.sccp-cse.sir
    check "behavior optimise.sccp-cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run-source optimise.sccp-cse.sir \
      --interface input.interface.json --request optimise.request.json
  fi

  check "ir-check loop.cse"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check loop.cse.sir
  check "ir-check nested.cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check nested.cse.sir
  check "ir-check const.cse"  0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check const.cse.sir
  check "ir-check cphi.cse"   0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cphi.cse.sir
  check "ir-check cse.cse"    0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cse.cse.sir
  check "ir-check merge3.cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check merge3.cse.sir

  for pair in \
      "loop.cfg.sir loop.cse.sir loop.request.json" \
      "nested.cfg.sir nested.cse.sir nested.request.json" \
      "const.cfg.sir const.cse.sir const.request.json" \
      "cphi.cfg.sir cphi.cse.sir cphi.request.json" \
      "cse.cfg.sir cse.cse.sir cse.request.json" \
      "merge3.cfg.sir merge3.cse.sir merge3.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # sccp followed by cse: the combined pipeline stays correct.
  for pair in \
      "loop.cfg.sir loop.sccp-cse.sir loop.request.json" \
      "nested.cfg.sir nested.sccp-cse.sir nested.request.json" \
      "const.cfg.sir const.sccp-cse.sir const.request.json" \
      "cphi.cfg.sir cphi.sccp-cse.sir cphi.request.json" \
      "cse.cfg.sir cse.sccp-cse.sir cse.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # Lower-cfg outputs: structural validity and unchanged behavior.
  for name in loop nested const cphi cse merge3; do
    check "ir-check $name.lower" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check "$name.lower.sir"
  done

  for pair in \
      "loop.cfg.sir loop.lower.sir loop.request.json" \
      "nested.cfg.sir nested.lower.sir nested.request.json" \
      "const.cfg.sir const.lower.sir const.request.json" \
      "cphi.cfg.sir cphi.lower.sir cphi.request.json" \
      "cse.cfg.sir cse.lower.sir cse.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  printf '{"entry":"f","args":[{"i64":"0"}]}\n' > swapcyc.request.json
  check "ir-check swapcyc.lower" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check swapcyc.lower.sir
  got_swapcyc=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run swapcyc.lower.sir --request swapcyc.request.json)
  report "$([ "$got_swapcyc" = '{"events":[],"result":{"i64":"1"}}' ] && echo 0 || echo 1)" "behavior swapcyc.lower ($got_swapcyc)"

  # Pipeline outputs (CFG -> SSA -> sccp/dce/cse -> CFG): structural validity.
  for name in loop nested const cphi cse merge3; do
    check "ir-check $name.pipeline" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check "$name.pipeline.sir"
  done

  for pair in \
      "loop.cfg.sir loop.pipeline.sir loop.request.json" \
      "nested.cfg.sir nested.pipeline.sir nested.request.json" \
      "const.cfg.sir const.pipeline.sir const.request.json" \
      "cphi.cfg.sir cphi.pipeline.sir cphi.request.json" \
      "cse.cfg.sir cse.pipeline.sir cse.request.json" \
      "merge3.cfg.sir merge3.pipeline.sir merge3.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # Three-way merge fixture: structural validity and behavior on every path.
  check "ir-check merge3.lower" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check merge3.lower.sir
  check "ir-check merge3.pipeline" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check merge3.pipeline.sir
  got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run merge3.lower.sir --request merge3.request.json)
  report "$([ "$got" = '{"events":[],"result":{"i64":"2"}}' ] && echo 0 || echo 1)" "behavior merge3.lower pick(7) ($got)"
  got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run merge3.lower.sir --request merge3.3.request.json)
  report "$([ "$got" = '{"events":[],"result":{"i64":"1"}}' ] && echo 0 || echo 1)" "behavior merge3.lower pick(3) ($got)"
  got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run merge3.lower.sir --request merge3.20.request.json)
  report "$([ "$got" = '{"events":[],"result":{"i64":"3"}}' ] && echo 0 || echo 1)" "behavior merge3.lower pick(20) ($got)"

  # Dead cycle fixture: the surviving program keeps the live chain only.
  check "ir-check deadcycle.dce" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check deadcycle.dce.sir
  for pair in "deadcycle.ssa.sir deadcycle.dce.sir deadcycle.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # Sibling-branch CSE fixture: both copies must survive CSE unchanged.
  check "ir-check cse_branch.cse" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check cse_branch.cse.sir
  for pair in "cse_branch.ssa.sir cse_branch.cse.sir cse_branch.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done

  # i64 bounds fixture: overflowing add and min/-1 div keep their behavior.
  check "ir-check edge.sccp" 0 env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-check edge.sccp.sir
  for pair in "edge.ssa.sir edge.sccp.sir edge.request.json"; do
    set -- $pair
    want=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$1" --request "$3")
    got=$(env STELLA_IMAGE="$STELLA_IMAGE" "$STELLA" ir-run "$2" --request "$3")
    report "$([ "$got" = "$want" ] && echo 0 || echo 1)" "behavior match $2 ($got)"
  done
fi

echo
echo "passed: $passed, failed: $failed"
[ "$failed" -eq 0 ]