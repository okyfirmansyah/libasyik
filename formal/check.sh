#!/bin/sh
# Checks the specs with TLC (needs java). The "bug" runs put a known bug back
# and must fail: they show that the model would catch it.
set -eu
cd "$(dirname "$0")"
VERSION=1.7.4
SHA256=936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88
JAR=${TLA2TOOLS:-$HOME/.cache/tla2tools-$VERSION.jar}
if [ ! -f "$JAR" ]; then
  mkdir -p "$(dirname "$JAR")"
  wget -q -O "$JAR.part" "https://github.com/tlaplus/tlaplus/releases/download/v$VERSION/tla2tools.jar"
  echo "$SHA256  $JAR.part" | sha256sum -c - >/dev/null
  mv "$JAR.part" "$JAR"
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cp ./*.tla "$tmp"; cd "$tmp"
java -cp "$JAR" pcal.trans -nocfg ServiceLifecycle.tla >pcal.log || { cat pcal.log; exit 1; }

# run ROOT DISCARD RESTART EXPECTED: EXPECTED is "ok" or a property name
status=0
run() {
  cat >run.cfg <<CFG
SPECIFICATION Spec
CONSTANTS
  QCap = ${5:-2}
  Root <- $1
  Kind <- MCKind
  Child = "child"
  DiscardQueued = $2
  RestartInDrain = $3
INVARIANTS CounterMatches QueueBounded NoFiberLeft
PROPERTIES RunTerminates EveryFutureSettles
CFG
  java -XX:+UseParallelGC -cp "$JAR" tlc2.TLC -deadlock -workers "${WORKERS:-4}" \
    -metadir states -config run.cfg MC >tlc.log 2>&1 && rc=0 || rc=$?
  if grep -q "No error has been found" tlc.log; then got=ok
  elif grep -q "Invariant NoFiberLeft is violated" tlc.log; then got=NoFiberLeft
  elif grep -q "Temporal properties were violated" tlc.log; then got=liveness
  else got="error (rc=$rc)"; fi
  n=$(sed -n 's/.* generated, \([0-9,]*\) distinct states found.*/\1/p' tlc.log | tail -1)
  if [ "$got" = "$4" ]; then r=PASS; else r=FAIL; status=1; cp tlc.log "${TLC_LOG:-/dev/null}"; fi
  echo "$r $1 qcap=${5:-2} discard=$2 restart=$3: $got (expected $4), $n states"
  rm -rf states
}
for root in RootPlain RootIo RootNested RootLoop; do
  run $root TRUE TRUE ok 2
  run $root TRUE TRUE ok 1
done
run RootPlain FALSE TRUE liveness      # queued tasks lost on stop
run RootIo TRUE FALSE NoFiberLeft      # bc8047e: I/O started while draining
exit $status
