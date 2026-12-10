#!/bin/bash
# Benchmark script for dead moved-from destructor elimination.
# Compares compilation output and instruction counts with/without the pass.
#
# Usage: ./run-dead-moved-from-dtor-benchmark.sh [clang-build-dir]
#
# The script uses opaque types (no standard library headers needed).

set -e

CLANG_DIR="${1:-$(dirname "$0")/../../../../build}"
CLANG="$CLANG_DIR/bin/clang"

if [ ! -x "$CLANG" ]; then
  echo "Error: clang not found at $CLANG"
  echo "Usage: $0 [clang-build-dir]"
  exit 1
fi

BENCH="$(dirname "$0")/dead-moved-from-dtor-bench.cpp"
if [ ! -f "$BENCH" ]; then
  echo "Error: benchmark file not found at $BENCH"
  exit 1
fi

TMPDIR=$(mktemp -d)
trap "rm -rf $TMPDIR" EXIT

echo "=========================================="
echo "Dead Moved-From Destructor Elimination"
echo "Benchmark Results"
echo "=========================================="
echo ""

# Compile without optimization
echo "Compiling WITHOUT optimization..."
"$CLANG" -cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm -O0 \
  "$BENCH" -o "$TMPDIR/without.ll" 2>/dev/null

# Compile with optimization
echo "Compiling WITH optimization..."
REMARKS=$("$CLANG" -cc1 -triple x86_64-unknown-linux-gnu -fclangir \
  -fclangir-dead-moved-from-dtor -emit-llvm -O0 \
  "$BENCH" -o "$TMPDIR/with.ll" 2>&1 | grep -c "eliminated dead moved-from destructor" || echo 0)

echo ""
echo "--- Summary ---"
echo ""

WITHOUT_LINES=$(wc -l < "$TMPDIR/without.ll")
WITH_LINES=$(wc -l < "$TMPDIR/with.ll")
WITHOUT_DTORS=$(grep -c 'call void @_ZN.*D[12]Ev' "$TMPDIR/without.ll" || echo 0)
WITH_DTORS=$(grep -c 'call void @_ZN.*D[12]Ev' "$TMPDIR/with.ll" || echo 0)
WITHOUT_BR=$(grep -c '  br label' "$TMPDIR/without.ll" || echo 0)
WITH_BR=$(grep -c '  br label' "$TMPDIR/with.ll" || echo 0)

echo "LLVM IR lines:        $WITHOUT_LINES -> $WITH_LINES ($((WITHOUT_LINES - WITH_LINES)) fewer)"
echo "Destructor calls:     $WITHOUT_DTORS -> $WITH_DTORS ($((WITHOUT_DTORS - WITH_DTORS)) eliminated)"
echo "Unconditional branches: $WITHOUT_BR -> $WITH_BR ($((WITHOUT_BR - WITH_BR)) eliminated)"
echo "Remarks emitted:      $REMARKS"
echo ""

# Per-function analysis
echo "--- Per-Function Breakdown ---"
echo ""
for func in bench_unique_ptr_move bench_string_move bench_vector_move \
            bench_shared_ptr_move bench_chained_ownership bench_loop_move \
            bench_move_to_local bench_conditional_move bench_use_after_move; do

  # Extract function body from without.ll
  w_dtors=$(sed -n "/define.*${func}/,/^}/p" "$TMPDIR/without.ll" | grep -c 'call void @_ZN.*D[12]Ev' || echo 0)
  o_dtors=$(sed -n "/define.*${func}/,/^}/p" "$TMPDIR/with.ll" | grep -c 'call void @_ZN.*D[12]Ev' || echo 0)
  elim=$((w_dtors - o_dtors))

  if [ $elim -gt 0 ]; then
    printf "  %-30s %d -> %d dtors (%d eliminated)\n" "$func" "$w_dtors" "$o_dtors" "$elim"
  elif [ $elim -eq 0 ]; then
    printf "  %-30s %d dtors (unchanged -- expected for negative cases)\n" "$func" "$w_dtors"
  fi
done

echo ""
echo "--- Diff ---"
echo ""
/usr/bin/diff "$TMPDIR/without.ll" "$TMPDIR/with.ll" | head -100 || true
