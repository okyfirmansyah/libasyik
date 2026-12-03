#!/bin/bash
# Runs every test case in its own process and fails if any of them does.
#
#   tools/test_each.sh TEST_BINARY [LOG_DIR]
#
# For ThreadSanitizer builds: GCC 10's TSan leaks memory mappings per fiber, so
# one process that runs all tests exceeds vm.max_map_count and dies.
set -u
bin=${1:?test binary}; logs=${2:-$(mktemp -d)}
mkdir -p "$logs"
supp=$(cd "$(dirname "$0")" && pwd)/tsan.supp
export TSAN_OPTIONS="suppressions=$supp ${TSAN_OPTIONS:-}"
run=; setarch "$(uname -m)" -R true 2>/dev/null && run="setarch $(uname -m) -R"
names=$($run "$bin" --list-test-names-only)
n=0 failed=0 reports=0
while IFS= read -r name; do
  [ -n "$name" ] || continue
  n=$((n + 1)); log=$logs/$n.log; start=$SECONDS
  # commas, brackets and backslashes are special in Catch2 test specs
  spec=$(printf %s "$name" | sed 's/[][,\\]/\\&/g')
  timeout "${TEST_TIMEOUT:-300}" $run "$bin" "$spec" >"$log" 2>&1 </dev/null; rc=$?
  r=$(grep -ac 'WARNING: ThreadSanitizer' "$log"); reports=$((reports + r))
  # Catch2 exits with 0 when the spec matches nothing
  if grep -aqE 'No test cases matched|No tests ran' "$log"; then rc=no-test; fi
  [ "$rc" = 0 ] || { failed=$((failed + 1)); echo "FAIL rc=$rc reports=$r $((SECONDS - start))s $log: $name"; }
done <<<"$names"
echo "$n tests, $failed failed, $reports ThreadSanitizer reports, ${SECONDS}s, logs in $logs"
[ $n -gt 0 ] && [ $failed -eq 0 ]
