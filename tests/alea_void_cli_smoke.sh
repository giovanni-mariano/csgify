#!/usr/bin/env bash
set -euo pipefail

bin=$1
fixtures=$2
out=$3
rm -rf "$out"
mkdir -p "$out"

common=(
  --project "$out/project"
  --max-depth 4
  --min-size 0.5
  --workers 1
  --scratch-bytes 65536
  --samples 5
  --domain-id domain:box-test
  --bounds "-1,-1,-1,11,6,3"
)

"$bin" voids "$fixtures/box.step" \
  --out "$out/coverage-first.json" \
  --out-mcnp "$out/geometry-first.i" \
  "${common[@]}" \
  2>"$out/first.log"

grep -q '"schema": "csgify.alea-coverage-certificate"' \
  "$out/coverage-first.json"
grep -q '"status": "certified"' "$out/coverage-first.json"
grep -q '"id": "domain:box-test"' "$out/coverage-first.json"
grep -q '"structural_exact_complement": true' "$out/coverage-first.json"
grep -q '"sample_count": 125' "$out/coverage-first.json"
grep -q 'stage alea_void_checkpoint: completed' "$out/first.log"
test -s "$out/geometry-first.i"
test -s "$out/project/project.sqlite"

# Omitted minimum size uses libalea's positive default.
"$bin" voids "$fixtures/box.step" --out "$out/default-coverage.json" \
  --out-mcnp "$out/default-geometry.i" --workers 1 2>"$out/default.log"
grep -q '"status": "certified"' "$out/default-coverage.json"

python3 - "$out/coverage-first.json" "$out/geometry-first.i" <<'PY'
import json, math, sys
from pathlib import Path

coverage = json.loads(Path(sys.argv[1]).read_text())
deck = Path(sys.argv[2]).read_text().splitlines()
shell, exterior = coverage["graveyard_cell_ids"]
for cell_id, importance in ((shell, 1), (exterior, 0)):
    card = next(i for i, line in enumerate(deck) if line.startswith(f"{cell_id} 0 "))
    assert f"IMP:N={importance}" in deck[card + 1], deck[card + 1]
    assert f"IMP:P={importance}" in deck[card + 1], deck[card + 1]

boxes = [line.split(" RPP ", 1)[1] for line in deck if " RPP " in line]
assert any(len(values := box.split()) >= 2
           and math.isclose(float(values[0]), -0.1)
           and math.isclose(float(values[1]), 1.1) for box in boxes), boxes
PY

"$bin" project status "$out/project" >"$out/project-status.txt"
grep -q '^Jobs: queued=0, running=0, succeeded=1, failed=0, cancelled=0$' \
  "$out/project-status.txt"
job_id=$(awk '$1 == "job" { print $2; exit }' "$out/project-status.txt")
test -n "$job_id"
"$bin" project events "$out/project" --job "$job_id" \
  >"$out/project-events.jsonl"
python3 - "$out/project-events.jsonl" "$job_id" <<'PY'
import json
import sys

path, job_id = sys.argv[1:]
with open(path, encoding="utf-8") as stream:
    events = [json.loads(line) for line in stream if line.strip()]
assert events
assert all(event["job_id"] == job_id for event in events)
assert [event["sequence"] for event in events] == list(range(1, len(events) + 1))
assert sum(event["phase"] == "finished" for event in events) == 1
assert events[-1]["outcome"] == "committed"
assert events[-1]["operation"] == "alea_void_generation"
assert events[-1]["artifact_id"]
assert {event["phase"] for event in events} >= {
    "certifying_solids", "terminal_verification", "committing", "finished"
}
PY

"$bin" voids "$fixtures/box.step" \
  --out "$out/coverage-resumed.json" \
  --out-mcnp "$out/geometry-resumed.i" \
  "${common[@]}" \
  2>"$out/resumed.log"

cmp "$out/coverage-first.json" "$out/coverage-resumed.json"
cmp "$out/geometry-first.i" "$out/geometry-resumed.i"
grep -q 'stage alea_void_resume: reused' "$out/resumed.log"
find "$out/project/objects" -type f -name '*.json' -size +0c | grep -q .
find "$out/project/objects" -type f -name '*.i' -size +0c | grep -q .

"$bin" coverage status "$out/coverage-resumed.json" \
  >"$out/coverage-status.txt"
grep -q '^Status: certified$' "$out/coverage-status.txt"
grep -q '^Ownership: samples=125, unique=125, gaps=0, overlaps=0' \
  "$out/coverage-status.txt"
grep -q '^INFO coverage:certified' "$out/coverage-status.txt"

"$bin" coverage queue "$out/coverage-resumed.json" \
  --out "$out/coverage-queue.json" \
  --source "$fixtures/box.step" \
  2>"$out/coverage-queue.log"
grep -q '"schema": "csgify.autonomy-queue"' "$out/coverage-queue.json"
grep -q '"coverage_certificate_digest": "fnv1a128:' \
  "$out/coverage-queue.json"
grep -q '"human_review": 0' "$out/coverage-queue.json"
"$bin" queue status "$out/coverage-queue.json" \
  --out "$out/coverage-queue-roundtrip.json"
cmp "$out/coverage-queue.json" "$out/coverage-queue-roundtrip.json"

# Status and review consume the same current-format readers as queue resume.
sed 's/"schema_minor": 2/"schema_minor": 1/' "$out/coverage-first.json" >"$out/old-coverage.json"
if "$bin" coverage status "$out/old-coverage.json" 2>"$out/old-coverage.log"; then
  exit 1
fi
grep -q 'unsupported Alea coverage certificate schema' "$out/old-coverage.log"

sed '/"coverage_scope_digest":/d' "$out/coverage-queue.json" >"$out/unbound-queue.json"
if "$bin" queue status "$out/unbound-queue.json" 2>"$out/unbound-queue.log"; then
  exit 1
fi
grep -q 'incomplete coverage queue' "$out/unbound-queue.log"

# The coarse lattice misses the intersection. Exact CAD evidence must block
# both the first export and a subsequent request served from the project cache.
for run in first resumed; do
  status=0
  "$bin" voids "$fixtures/overlapping_boxes.step" "${common[@]}" \
    --bounds '-1,-1,-1,20,20,20' --out "$out/blocked-$run.json" \
    --out-mcnp "$out/blocked-$run.i" 2>"$out/blocked-$run.log" || status=$?
  test "$status" -eq 1
  test ! -e "$out/blocked-$run.i"
done
cmp "$out/blocked-first.json" "$out/blocked-resumed.json"
grep -q 'stage alea_void_resume: reused' "$out/blocked-resumed.log"
python3 - "$out/blocked-first.json" <<'CHECK'
import json, sys
with open(sys.argv[1]) as f:
    cert = json.load(f)
assert cert["status"] == "blocked_overlap"
assert cert["coverage"]["overlap_count"] == 0
assert cert["source_overlap_count"] == 1
pair, = cert["source_overlaps"]
assert abs(pair["intersection_volume"] - 1) < 1e-9
CHECK

"$bin" voids --help | grep -q 'Generate modeled-domain voids with libalea'
"$bin" coverage --help | grep -q 'searchable Qt 6 coverage decision panel'
