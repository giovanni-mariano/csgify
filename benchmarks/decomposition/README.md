# Decomposition benchmarks

This harness measures bounded `decompose-apply` runs while keeping large or
licensed STEP models outside the repository. `cases.json` identifies such
models by SHA-256, preventing an accidental comparison with a different file.

Build csgify first, then run the small harness check:

```bash
python3 benchmarks/decomposition/run.py --case l_shape \
  --output /tmp/csgify-benchmark-l-shape
```

Run the Triangle comparison:

```bash
python3 benchmarks/decomposition/run.py --case triangle --repeat 3 \
  --output /tmp/csgify-benchmark-triangle
```

Every repetition retains the MCNP/STEP outputs, report, progress stream,
decision log, stdout/stderr, GNU `time -v` evidence, and a normalized
`result.json`. The command returns non-zero if any repetition times out or
csgify does not complete successfully; partial artifacts remain available for
diagnosis.

Wall-time thresholds are intentionally not ordinary CTest tests. Correctness
belongs in CI; performance comparisons belong on a controlled machine with a
known compiler, OCCT build, and input digest.

## DET-20522-A geometry qualification

For the CATIA revision with SHA-256
`c8d394f35deccf6acc2a837299dd6a250189f5b5e9e261d7c6a3cd7f4a2e6787`,
`det20522.py` lists occurrences directly from the STEP assembly records.
Select a path from that inventory to extract a subtree. The extraction
carries the usage relationships and transformations from the document root
through the selected occurrence, including placements inside the subtree.
Paths distinguish two uses of the same part definition. The helper checks the
source digest because its entity indexing and inverse links are specific to
this CATIA export. It extracts geometry for qualification in the root frame.
Material mapping and selection of the installed configuration are analyst inputs.

```sh
python3 benchmarks/decomposition/det20522.py ../cad_models/DET-20522-A.stp \
  --inventory occurrences.tsv
python3 benchmarks/decomposition/det20522.py ../cad_models/DET-20522-A.stp \
  --occurrence 17/1109429/1109416/1109403/1109390/1109377/1109364/1029338 \
  --out frame-pipes.step
csgify shatter frame-pipes.step --out frame-pipes.i --all --keep-union-cells \
  --report frame-pipes.json
csgify check-geometry frame-pipes.step --deck frame-pipes.i
```

For that placed frame-pipe occurrence, the expected geometry-only result is
four CAD solids, four written cells, and an export gate reporting zero
overlaps and zero unknown overlap results. The two profiled walls each have
five axial annuli. Each wall emits one cell after OCCT checks the reconstructed
solid against the source. Cross-occurrence overlaps and coverage of a modeled
domain need a separate check on the integrated assembly. The readback command
independently loads the source STEP and written
MCNP deck and checks the count of occupied bodies and cells at 8,192 points
per CAD solid. It reports how many bodies received an interior probe. Small
features can fall between probes.

If a written deck disagrees with the CAD after fragment merging, the shatter
command can keep the original partition. Use a fresh output path and repeat
the readback against the same placed STEP. The union can still occupy a single
cell, though retaining its boundaries can increase the surface count.

```sh
csgify shatter part.step --out part-fragments.i --all --keep-fragments \
  --keep-union-cells --report part-fragments.json
csgify check-geometry part.step --deck part-fragments.i
```
