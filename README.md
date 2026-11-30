# csgify

`csgify` converts STEP CAD models into Alea CSG systems for neutronics workflows.

This first engine pass targets Open CASCADE Technology 8.0.0 APIs and links to
`../libalea`. CMake requires `OpenCASCADE 8.0.0 EXACT`, so older system OCCT
packages are rejected.

Current scope:

- import STEP through OCCT
- optionally run OCCT shape healing
- traverse solids and faces
- convert plane, sphere, and cylinder faces to Alea halfspaces
- represent arbitrary cylinder axes as Alea general quadrics
- build one Alea cell per converted solid
- export the resulting system to MCNP through libalea
- emit structured diagnostics for unsupported spline and other analytic faces

Project style is described in [docs/PHILOSOPHY.md](docs/PHILOSOPHY.md): small
core, explicit data flow, command-line first, and useful failure reports.
The broader implementation plan is in
[docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md).
The non-convex path is tracked in [docs/DECOMPOSITION.md](docs/DECOMPOSITION.md).
Certified LLM action queues are documented in
[docs/AUTONOMY.md](docs/AUTONOMY.md).
The CLI-only prototype workflow for Codex, Pi, and Claude is documented in
[docs/CLI_AGENT_PROTOTYPE.md](docs/CLI_AGENT_PROTOTYPE.md); it does not require
an MCP server or embedded model runtime.

The autonomous workflow now includes a versioned `context` bundle for external
LLMs, durable `autonomy --resume` queues, audited human rejections through
`queue reject`, and a Qt multi-item geometry-review queue. Geometry mutations
remain gated by freshly regenerated OCCT evidence and the deterministic safety
policy.

`project init` creates a conservative, versioned `project-policy.json` without
overwriting user changes. `context --project` and fresh `autonomy --project`
discover it automatically; `--policy-file` selects an explicit external file.
The policy binds import units and healing settings to the authority and
approximation budgets advertised to an external planner.

With the Qt build, `csgify project review` opens a New/Open launcher. The
workspace can select a STEP source, display and apply the effective project
preparation policy during asynchronous import, edit the supported policy
settings without dropping advanced restrictions, and export reviewed STEP or
gated MCNP output without closing the project. Successful exports are also
copied into the project's immutable artifact store.

Use Codex, Claude Code, or another external agent for conversation and planning.
The agent reads `csgify context`, submits structured proposals through
`csgify autonomy --mode propose`, and uses the Qt workspace for human review.
No separate LLM API key is required by csgify for this workflow. See
[docs/CLI_AGENT_PROTOTYPE.md](docs/CLI_AGENT_PROTOTYPE.md).

The embedded advisory chat is disabled by default. It is available only with
`CSGIFY_ENABLE_EMBEDDED_CHAT=1`; provider setup and privacy boundaries are in
[docs/AGENT_WORKFLOW.md](docs/AGENT_WORKFLOW.md#embedded-project-conversation).

The Qt queue labels its active authority as Advisory, Assisted, or Delegated
and keeps model-written explanation separate from authoritative engine
evidence and deterministic policy results. Every pending item shows its
evaluated and current document revisions. A revision mismatch is visibly
**stale**, disables review, and requires asynchronous evidence regeneration.

## Analyst manual

The [analyst manual](manual/index.md) has illustrated, downloadable exercises
for pipe filling, bolt removal and bore healing, and exact decomposition.
Build the Zensical site locally with Python 3.11 or later.

```sh
python3 -m venv build/docs-venv
build/docs-venv/bin/python -m pip install -r requirements-docs.txt
build/docs-venv/bin/zensical build --strict
build/docs-venv/bin/zensical serve
```

The static site is written to `build/manual`.

## Add the contents of a pipe

When STEP supplies only the wall of a straight cylindrical or tapered pipe,
`fill-pipe` creates a separate solid from the inner surface and the two end
planes. Select the wall's occurrence ID from `csgify inspect` and specify
an unused MCNP material number and a positive mass density in g/cm³.
The default wall material and numbers assigned by `--material-map` are reserved.

```sh
csgify fill-pipe pipe.step --host solid:1 --material 7 --density-g-cm3 0.997 --out-step filled.step
csgify fill-pipe pipe.step --host solid:1 --material 7 --density-g-cm3 0.997 --out filled.i
```

In the Qt geometry workspace, select the pipe wall in the tree or viewport and
choose **Fill bore…**. Select an existing material or enter a new material number
and mass density. **Preview fill** shows the axial section, the two cap
centres and the certified volume. **Apply fill** adds the fill solid beneath the
pipe in the assembly tree. **Undo** restores the preceding revision, including
the material list.

Both examples fill the bore up to the pipe ports. A full fill accepts any
material phase and allows it to be unspecified. The STEP output contains the
wall and fill solids.
The MCNP output assigns the contents to material 7 at mass density 0.997.
Use `--material-map` for wall assignments and supply the material compositions
in the transport deck. MCNP export warns when a material cell has zero density
and identifies the cell and material number to correct before transport.
For a connected circuit, Ctrl-click the straight or tapered pipe walls in the
geometry tree or viewport and choose **Fill circuit…**. Enter the circuit ID
you want in the material inventory. Select the two rows for each joint and
choose **Connect pair**. Mark each remaining end as capped, open to the domain,
or an external interface. Use the port centres and bore radii to identify
joints.

Choose a full fill or enter a partial liquid volume percentage under gravity
along −Z. For a partial fill, choose an existing gas material to model the
remaining space or explicitly leave it unassigned. **Preview fill** checks
the connections and displays the total volume. Partial fills also show the
liquid and gas-space volumes. The preview shows the whole lumen, with green
rings at joints and amber rings at outer
ends. **Apply fill** creates the modeled phase bodies under the circuit ID.
Undo removes the whole fill in one step.

## Heal a bore into its host

Use **Heal bore…** in the Qt inspection workspace after selecting one or two
hosts. Pick one cylindrical bore wall per host and optionally select the
hardware to remove. **Preview healing** shows the material volumes and CSG
build counts. **Apply healing** replaces each host with its healed solid using
its existing material and density. One undo restores the hosts and hardware.

```sh
csgify heal-bore joint.step --face face:1.7 --face face:2.7 \
  --remove solid:3 --material-map materials.json --approx-volume 5% --approx-body-volume 100% \
  --out healed.i --out-step healed.step --log healing.log
```

Use `inspect` to find the cylindrical face IDs. Omit the output paths for a
preview, or omit `--remove` for an empty bore. Removing an entire bolt
requires a 100% per-body allowance. Use `--approx-body-volume` to set that
allowance independently of the document budget.

The operation accepts a complete straight cylindrical bore with planar rims
in each host. Preview checks the healed geometry for missing fill and for
intersections with surrounding solids. Final MCNP export runs the production
geometry checks. CSG build counts are available when the conversion succeeds
for the entire model. The decision log supports replay on the original STEP.

For a healed solid that still needs decomposition, use
`csgify shatter healed.step --out healed.i --all --keep-union-cells`.
This preserves a material cell whose region is a Boolean union of certified
pieces. Use the same option on the original model for a comparable export.
`decompose-apply`, `heal-bore`, and `view` also accept this option.

Use `csgify check-geometry healed.step --deck healed.i` to compare the
written cells with the edited STEP at 8,192 points per solid. This geometry
check also works with placeholder material IDs before densities are available.
It reports mismatches and the number of solids sampled internally. If merging
fragments produces a mismatch, repeat shatter with `--keep-fragments` and
`--keep-union-cells`, then check the new deck. Retaining the original
partition can increase the number of written surfaces.

## Review the material inventory

Open **Material inventory…** in the geometry workspace to review the applied
revision. Open a mapped assembly with `csgify view input.step --material-map materials.json`.
**Load expected volumes…** compares it with an independent JSON
reference. **Export CSV…** saves the displayed rows. The CLI uses the same
measurements and reference format.

```sh
csgify inventory pipe.step --material-map materials.json --expected volumes.json > before.csv
csgify fill-pipe pipe.step --host solid:1 --material 7 --density-g-cm3 0.997 \
  --material-map materials.json --inventory --expected volumes.json > after.csv
```

For example, `volumes.json` can specify both a material total and a circuit
identified by its contained-medium request ID. For a single bore the CLI and Qt use
`medium:bore:` followed by the pipe’s component instance ID from `inspect`.

```json
[
  {"material": 7, "expected_cm3": 4.5},
  {"material": 7, "circuit": "medium:bore:inst:87c139dc44ef0cef4218fe9e279fa95d", "expected_cm3": 4.5}
]
```

All volumes are in cm³. Difference is modeled minus expected. Material totals
already include the circuit detail rows. An expected material or circuit
absent from the model appears with zero modeled volume. Assignment sources
show body counts, including document defaults, and a separate count flags
zero-density material bodies. A blank expected value means no reference was
supplied for that row.

The inventory sums active CAD bodies. Overlapping bodies contribute to each
owner's volume, so run the separate coverage checks before accepting the
totals. The live session retains generated circuit identities. On reimport,
STEP supplies geometry and labels; supply a material map for the new session.

## OCCT 8 setup

The `/home/giovanni/OCCT-8_0_0` directory is the OCCT source tree. Build and
install it into a separate prefix first:

```sh
cmake -S /home/giovanni/OCCT-8_0_0 \
  -B /home/giovanni/OCCT-8_0_0-build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/home/giovanni/OCCT-8_0_0-install \
  -DINSTALL_DIR=/home/giovanni/OCCT-8_0_0-install \
  -DBUILD_MODULE_Draw=OFF \
  -DBUILD_MODULE_Visualization=OFF

cmake --build /home/giovanni/OCCT-8_0_0-build --parallel 2
cmake --install /home/giovanni/OCCT-8_0_0-build
```

`csgify` requires `OpenCASCADE 8.0.0 EXACT`, so CMake will reject the system
OCCT 7.8.1 package.

Build `csgify`:

```sh
cmake --preset occt8
cmake --build --preset occt8
```

Configuration compiles and links an Alea API probe before generating the main
build. If `../libalea/include` is newer than `../libalea/bin`, rebuild libalea;
csgify deliberately refuses a mismatched header/archive pair.

### macOS build

The `macos` preset uses OCCT 8.0.0 installed under
`build/deps/occt-install`, the neighboring `../libalea.c` checkout, and local
CMake/Ninja tools under `build/tools`. After those dependencies are built:

```sh
build/tools/bin/cmake --preset macos
build/tools/bin/cmake --build --preset macos
```

Lua and the native Qt viewer are enabled. The preset discovers Homebrew Qt 6
under `/opt/homebrew/opt/qtbase`; override `CMAKE_PREFIX_PATH` for another
installation. OCCT must include its visualization libraries and FreeType
(`USE_FREETYPE=ON`) for text labels. The macOS viewer uses Cocoa and does not require XQuartz or a `DISPLAY` variable.

```sh
./build/csgify viewer-check
./build/csgify view tests/fixtures/l_shape.step
./build/csgify project review
```

The legacy X11 viewer and standalone PNG decision-packet renderer remain
unavailable on macOS; decision packets retain their SVG overview.
The Qt viewer can capture PNG artifacts through its native renderer.
To verify actual rendering (opens and closes a test window):

```sh
QT_QPA_PLATFORM=cocoa CSGIFY_NATIVE_VIEW_CAPTURE="$PWD/build/native-viewer.png" \
  ./build/csgify_qt_decision_widget tests/fixtures/l_shape.step
```

Use `-DCSGIFY_LIBALEA_ROOT=/path/to/libalea` to select another Alea checkout.

Worker memory budgets use `RLIMIT_AS` on Linux. On macOS, the bounded-process
runner checks the worker's resident memory approximately every 20 ms and its
peak resident memory at exit. Exceeding the budget terminates the process group
and reports `memory_bytes`; a child that already exited is still marked failed.
This is a monitored budget, permits brief overshoot, and does not aggregate
memory across descendants. Limit setup or monitoring errors fail the operation
explicitly rather than running silently without protection.

Run:

```sh
./build/csgify input.step output.i
```

Inspect a model before conversion:

```sh
./build/csgify inspect input.step --report report.json
```

Open the Qt 6 human-decision viewer (when Qt6 Widgets was found by CMake):

```sh
./build/csgify viewer-check
./build/csgify view input.step --select solid:1 --candidate best \
  --log decisions.json --out reviewed.i
```

Opening `view` without a precomputed proposal is an actionable inspection
workflow. Selecting a shape marked **Needs decomposition** explains the
blocker and enables **Generate decomposition options**. **Resolve all
certifiable shapes** runs the bounded fixed-point coordinator across the
document; it applies only engine-certified changes and leaves uncertain
residuals unchanged for explicit review.

The window embeds the OCCT view beside the model tree and proposal evidence.
An adaptive XY reference floor and a color-coded XYZ trihedron provide scale
and orientation references; both can be toggled from the review panel. The
floor is rendered behind geometry and placed below the model bounds, so it
does not cross selected parts. Selection
is cyan and remains visually distinct from proposal, warning, overlap, and
provisional job states. Decomposition candidates have non-mutating
Before/Preview/Verified-result modes; the
preview colors exact, residual, and sliver pieces separately and verifies its
piece count and volume against the proposal.
Accept/Reject remain human decisions; `Ctrl+Enter` deliberately accepts a
non-removal proposal, while removal always uses its scoped confirmation.
Risky applicable geometry displays its
volume/deviation/residual metrics and asks for confirmation. Accepted changes
and Undo use the normal session journal and decision log. Use
`--viewer-backend x11` for the legacy frontend, or configure with
`-DCSGIFY_ENABLE_QT_VIEWER=OFF` to build without Qt.

`inspect` writes a machine-readable report with summary counters, diagnostics,
and allowed actions for human or agent preprocessing. It does not create Alea
cells or export neutronics input.

For composed preprocessing, spline approximation is opt-in and bounded:

```sh
./build/csgify preprocess input.step --safe-all --max-deviation 1e-6 \
  --out-step simplified.step --report report.json
```

Without `--max-deviation`, `--safe-all` leaves spline faces untouched and
reports them as remaining decisions. Feature-removal candidates are also left
untouched unless `--apply-removal-candidates high|medium` is supplied.

The standalone `auto-fit` command always requires `--max-deviation`; there is
no unbounded batch-fitting mode in the CLI or Lua API.

The report includes stable traversal IDs for decisions:

- solids: `solid:1`, `solid:2`, ...
- faces: `face:1.4` means solid 1, face 4

Diagnostics include `shape_id`, and the report contains `solids[]` and `faces[]`
sections with volume, area, bounding box, surface type, and convertibility flags.
`solids[]` also includes semantic-cleanup metrics such as `volume_fraction`,
`bbox_diagonal_fraction`, bbox extents/aspect ratio, and `cleanup_candidates`
flags for small-volume, small-bbox, thin-plate, and long-body solids.
It also reports `replacement_candidates` for currently supported simple
replacements, including bbox, conservative bbox-cylinder, fitted cylinder,
fitted sphere, and fitted cone volume metrics. These are decision metrics, not
automatic approval.

Calculate volume, or compare original and simplified models:

```sh
./build/csgify volume input.step
./build/csgify volume original.step --compare simplified.step --rel-tol 1e-4
./build/csgify volume original.step --compare simplified.step --abs-tol 0.01
```

The comparison command exits with success only when the absolute and relative
tolerances that were provided are both satisfied. If no tolerance is provided,
the command reports the delta and requires exact equality.

Run a first in-memory simplification and export:

```sh
./build/csgify simplify input.step --replace-solid-bbox solid:1 --out simplified.i
./build/csgify simplify input.step --replace-solid-bbox-cylinder solid:1 --out simplified.i
./build/csgify simplify input.step --replace-solid-fitted-cylinder solid:1 --out simplified.i
./build/csgify simplify input.step --replace-solid-fitted-sphere solid:1 --out simplified.i
./build/csgify simplify input.step --replace-solid-fitted-cone solid:1 --out simplified.i
./build/csgify simplify input.step --decompose-planar solid:1 --out simplified.i
./build/csgify simplify input.step --remove-solid solid:1 --out simplified.i
```

`--replace-solid-bbox` suppresses the selected CAD solid and adds a synthetic
axis-aligned box from its bounding box. Synthetic bodies are emitted directly to
Alea; no decision file is involved yet.
`--replace-solid-bbox-cylinder` suppresses the selected CAD solid and adds a
conservative axis-aligned cylinder: the longest bbox axis becomes the cylinder
height and the larger transverse bbox extent sets the radius. It reports the
original/replacement volume delta.
`--replace-solid-fitted-cylinder`, `--replace-solid-fitted-sphere`, and
`--replace-solid-fitted-cone` use the dominant matching OCCT analytic face as
the primitive source and report the volume delta before export. Fitted cones are
exported as an explicit CSG intersection of a cone side and two cap planes.
Axis-aligned cones use libalea cone surfaces, producing MCNP `KX`, `KY`, `KZ`
or translated `K/X`, `K/Y`, `K/Z` cards. Arbitrary-axis cones fall back to a
general quadric `GQ` side. Neither path requires libalea's TRC macrobody
exporter.

Replacement commands also accept volume guards:

```sh
./build/csgify simplify input.step --replace-solid-fitted-cylinder solid:1 \
  --out simplified.i --max-rel-delta 0.01
./build/csgify simplify input.step --replace-solid-bbox solid:1 \
  --out simplified.i --max-abs-delta 0.001
./build/csgify simplify input.step --replace-solid-fitted-cylinder solid:1 \
  --out simplified.i --report simplified-report.json
```

When a guard is provided, the command checks the replacement candidate metrics
from the analysis report before modifying the model. `--report` writes the
post-preprocessing conversion report for agent tooling.

The same guard logic is available through the C++ API:
`replacement_metrics_for_operation(...)` reads metrics from an analyzed solid,
and `check_replacement_limits(...)` validates a proposed operation against
`ReplacementLimits`. `apply_replacement_operation(...)` applies an explicit
replacement, while `apply_checked_replacement_operation(...)` validates limits
and mutates the model only if the check passes. This keeps future Lua or agent
bindings on the same decision path as the CLI.

For production approximation, prefer the cumulative symmetric-difference
budget. Percentages require an explicit `%` suffix; equal signed volume does
not hide moved or exchanged geometry:

```sh
./build/csgify simplify input.step --replace-solid-fitted-cylinder solid:1 \
  --out simplified.i --approx-volume 1% --max-deviation 0.05

# Presets expand to explicit report fields: conservative=0.1%, moderate=1%,
# permissive=2%. Per-action/body and added/removed limits can be tighter.
./build/csgify simplify input.step --shatter solid:1 --out simplified.i \
  --approx-preset conservative --approx-action-volume 0.05%
```

Accepted actions accumulate `added + removed` volume in a document and
source-body ledger. Failed actions roll back geometry and ledger together.
`--protect solid:N` and `--protect-material ID` are hard approximation
barriers. Approximation never relaxes the production MCNP overlap gate.

Small input overlaps can instead be repaired by assigning the shared region to
one component. `decompose-apply --approx-volume P%` does this automatically
using stable-ID ownership, charges the exact OCCT subtraction to the losing
component's ledger, decomposes the cut result, and still requires zero overlap
at final emission. For an explicit choice use:

```sh
./build/csgify simplify input.step --resolve-overlap solid:3 \
  --owner solid:1 --out intermediate.i --out-step intermediate.step \
  --approx-volume 0.1%
```

The explicit single-step command may correctly stop before MCNP emission when
the cut result needs decomposition; its STEP/log can be continued, or the
document operation can be followed by `shatter` through Lua/replay.

MCNP output is installed atomically only after geometry safety passes. Positive
cell overlap and unknown Boolean membership always block. Coverage is reported
as `not_configured` unless the user supplies a real non-emitting modeled-domain
container; it is never inferred from the assembly bounding box:

```sh
./build/csgify simplify model.step --shatter solid:2 --out model.i \
  --mcnp-domain solid:1 --require-domain-coverage
```

With a domain, csgify measures `domain - union(explicit material/void cells)`,
checks cells outside the domain, and combines that with the mandatory overlap
test. Status and measured volumes are written under
`mcnp_geometry_safety`. Intentional empty regions must be explicit cells (for
example material ID 0 / zero density), otherwise they are classified as gaps.

Every session mutation is atomic. Successful operations create a monotonic
document revision; failed operations and geometry that introduces overlaps are
rolled back. C++, C, and Lua expose the current revision and undo operation:

```lua
print(s:document_revision(doc)) -- 0 after load
s:remove_solid(doc .. "/solid:2")
s:undo_last_mutation(doc)       -- restored state, new revision
```

For large cleanup sets, `remove_solids` suppresses every listed stable ID as
one atomic mutation and runs the complete post-mutation analysis once:

```lua
s:remove_solids({
    doc .. "/solid:2",
    doc .. "/solid:7",
    doc .. "/solid:19",
})
```

Machine-readable outputs carry explicit schema names and versions. Conversion
reports include `geometry_certificate` records for solids and `provenance[]`
records connecting replacements, decomposed pieces, Boolean bodies, and
removals to source IDs and tolerance budgets. Lua can inspect the same central
operation contract with `csgify.operations()`.

Phase 2 has started with explicit planar decomposition:
`--decompose-planar` splits a selected solid using its planar faces, suppresses
the original solid, and converts the resulting pieces. The command writes
volume-preservation diagnostics and a structured `decomposed_pieces[]` report
section with per-piece volume, bbox, face count, and convertibility flags.
Directed splits are volume-guarded, and final pieces must pass Boolean
face-halfspace containment certificates. Intermediate pieces may still require
further decomposition or surface replacement; uncertified mutations are
rejected atomically.
Axis-aligned torus faces are supported through libalea `TX`, `TY`, and `TZ`
surfaces; arbitrary-axis tori still require replacement or a future
transform-aware emitter.

The engine deliberately stops on unresolved spline faces. It proposes analytic
fits and applies them only under an explicit per-operation deviation budget;
otherwise the face remains a recorded user decision.
