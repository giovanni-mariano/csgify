#!/usr/bin/env bash
set -euo pipefail

bin=$1
fixtures=$2
out=$3
rm -rf -- "$out"
mkdir -p "$out"

project="$out/project"
blocked="$out/coverage-blocked.json"
corrected="$out/coverage-corrected.json"
queue="$out/coverage-queue.json"
resolved="$out/coverage-resolved-queue.json"

# Index a real overlapping model. The project remains useful even though MCNP
# ownership is intentionally unsafe at this point.
"$bin" inspect "$fixtures/overlapping_boxes.step" --allow-overlaps \
  --project "$project" --report "$out/overlap-report.json" \
  >"$out/inspect.stdout" 2>"$out/inspect.stderr"

common=(--max-depth 4 --min-size 0.5 --workers 1 --scratch-bytes 65536
        --samples 5 --domain-id domain:phase9-workspace
        --bounds '-1,-1,-1,20,20,20')

# A valid certificate is still emitted on the expected safety failure.
set +e
"$bin" voids "$fixtures/overlapping_boxes.step" --out "$blocked" \
  --out-mcnp "$out/blocked.i" --project "$project" "${common[@]}" \
  >"$out/blocked.stdout" 2>"$out/blocked.stderr"
blocked_status=$?
set -e
test "$blocked_status" -eq 1
grep -q '"status": "blocked_overlap"' "$blocked"
test ! -e "$out/blocked.i"
grep -q '"source_overlap_count": 1' "$blocked"

set +e
"$bin" coverage queue "$blocked" --source "$fixtures/overlapping_boxes.step" \
  --out "$queue" 2>"$out/queue.stderr"
queue_status=$?
set -e
test "$queue_status" -eq 2
grep -q '"human_review": 1' "$queue"
grep -q 'coverage_resolve_overlap_ownership' "$queue"

# Coverage findings cannot be dismissed as harmless geometry.
item_id=$(sed -n 's/.*"id":"\([^"]*\)".*/\1/p' "$queue" | head -1)
test -n "$item_id"
set +e
"$bin" queue reject "$queue" "$item_id" --rationale unsafe \
  --out "$out/rejected.json" >"$out/reject.stdout" 2>"$out/reject.stderr"
reject_status=$?
set -e
test "$reject_status" -ne 0
grep -q 'queue_item_not_rejectable' "$out/reject.stderr"

# Construct the complete Qt workspace with real project/certificate/queue
# attachments. Smoke mode closes on the event loop without loading STEP.
# Existing API credentials must not opt the user into embedded chat.
env -u CSGIFY_ENABLE_EMBEDDED_CHAT QT_QPA_PLATFORM=offscreen \
  OPENAI_API_KEY=unused-test-key CSGIFY_OPENAI_MODEL=unused-test-model \
  "$bin" project review "$project" \
  --source "$fixtures/overlapping_boxes.step" --coverage "$blocked" \
  --queue "$queue" --smoke-test
python3 - "$project/project.sqlite" <<'PY'
import sqlite3, sys
with sqlite3.connect(sys.argv[1]) as db:
    assert db.execute("SELECT COUNT(*) FROM agent_conversations").fetchone()[0] == 0
PY

# The optional simulator remains available only after explicit opt-in.
CSGIFY_ENABLE_EMBEDDED_CHAT=1 QT_QPA_PLATFORM=offscreen \
  OPENAI_API_KEY= CSGIFY_OPENAI_MODEL= \
  "$bin" project review "$project" --smoke-test
python3 - "$project/project.sqlite" <<'PY'
import sqlite3, sys
with sqlite3.connect(sys.argv[1]) as db:
    assert db.execute("SELECT COUNT(*) FROM agent_conversations").fetchone()[0] == 1
PY

# In this fixture the second box can be suppressed. Export the same document
# after that decision, then certify the exported STEP in the original domain.
repaired="$out/repaired.step"
journal="$out/repair.jsonl"
"$bin" simplify "$fixtures/overlapping_boxes.step" --remove-solid solid:2 \
  --out "$out/repaired.i" --out-step "$repaired" --log "$journal"
"$bin" voids "$repaired" --out "$corrected" --project "$project" \
  --out-mcnp "$out/corrected.i" "${common[@]}"
grep -q '"status": "certified"' "$corrected"

# Refusal also preserves an in-place queue. A valid certificate for another
# STEP, project, bounding box or sampling policy cannot clear this blocker.
cp "$queue" "$out/original-queue.json"
refuse() {
  local expected=$1
  shift
  local rc=0
  "$bin" coverage queue "$@" --resume "$queue" --out "$queue" 2>"$out/refusal.log" || rc=$?
  test "$rc" -eq 1
  grep -Fq -- "$expected" "$out/refusal.log"
  cmp "$queue" "$out/original-queue.json"
}
refuse 'require --repair-log' "$corrected"
refuse 'does not match' "$blocked" --source "$repaired"
"$bin" voids "$fixtures/box.step" --out "$out/unrelated.json" --project "$project" "${common[@]}"
refuse 'no successful revised STEP export' "$out/unrelated.json" --repair-log "$journal"
"$bin" voids "$repaired" --out "$out/other-project.json" --project "$out/other" "${common[@]}"
refuse 'verification policy differs' "$out/other-project.json" --repair-log "$journal"
"$bin" voids "$repaired" --out "$out/other-domain.json" --project "$project" "${common[@]}" \
  --bounds '-1,-1,-1,21,20,20'
refuse 'verification policy differs' "$out/other-domain.json" --repair-log "$journal"
"$bin" voids "$repaired" --out "$out/other-policy.json" --project "$project" "${common[@]}" --samples 3
refuse 'verification policy differs' "$out/other-policy.json" --repair-log "$journal"

# A log from an unmodified document cannot establish a repair revision.
python3 - "$journal" "$out/unrevised.jsonl" <<'PYTHON'
import json, sys
with open(sys.argv[1]) as src, open(sys.argv[2], "w") as dst:
    for record in map(json.loads, src):
        if record.get("op") == "export_step":
            record["params"]["document_revision"] = 0
        print(json.dumps(record), file=dst)
PYTHON
refuse 'invalid coverage repair document_revision' "$corrected" --repair-log "$out/unrevised.jsonl"

# The exported bytes can move after the repair.
mv "$repaired" "$out/relocated.step"
"$bin" coverage queue "$corrected" --repair-log "$journal" --source "$out/relocated.step" \
  --resume "$queue" --out "$resolved"
"$bin" coverage queue "$corrected" --resume "$resolved" --out "$out/repeated.json"
cmp "$resolved" "$out/repeated.json"
python3 - "$queue" "$resolved" "$journal" <<'PYTHON'
import json, sys
with open(sys.argv[1]) as f:
    original = json.load(f)
with open(sys.argv[2]) as f:
    resolved = json.load(f)
with open(sys.argv[3]) as f:
    export, = (op for op in map(json.loads, f) if op.get("op") == "export_step")
repair, = resolved["coverage_repairs"]
item, = resolved["items"]
assert resolved["summary"]["human_review"] == 0
assert item["executed"] and item["execution_ok"]
assert repair["previous_certificate"] == original["coverage_certificate_digest"]
assert repair["replacement_certificate"] == item["review_rationale"] == resolved["coverage_certificate_digest"]
assert repair["source_digest"] == original["source_digest"] == export["params"]["source_digest"]
assert repair["export_digest"] == resolved["source_digest"] == export["params"]["export_digest"]
assert repair["document_revision"] == export["params"]["document_revision"] > 0
assert repair["export_sequence"] == export["seq"]
assert repair["document_id"] == export["target"]["shape_id"]
PYTHON

# Qualify the LLM automatic path and its final reproducible recipe in the same
# workspace scenario.
"$bin" autonomy "$fixtures/l_shape.step" \
  --actions "$fixtures/autonomy_decompose.json" --mode auto \
  --queue-report "$out/autonomy.json" --log "$out/decisions.json" \
  --out "$out/final.i" --out-step "$out/final.step"
test -s "$out/final.i"
test -s "$out/final.step"
grep -q '"approval_mode":"automatic"' "$out/decisions.json"

"$bin" compact "$out/decisions.json" --out "$out/recipe.lua" \
  --preserve-step-exports
test -s "$out/recipe.lua"
grep -Eq 'apply_decomposition_candidate|decompose_by_face' "$out/recipe.lua"

QT_QPA_PLATFORM=offscreen "$bin" project review "$project" \
  --source "$fixtures/l_shape.step" --coverage "$corrected" \
  --queue "$out/autonomy.json" --smoke-test

"$bin" project status "$project" --limit 10 >"$out/project-status.txt"
grep -q '^Assembly: sources=1' "$out/project-status.txt"
grep -Eq '^Cache: artifacts=[1-9]' "$out/project-status.txt"
grep -Eq 'spatial=[1-9]' "$out/project-status.txt"
