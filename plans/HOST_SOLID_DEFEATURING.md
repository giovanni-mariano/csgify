# Host solid defeaturing for simpler MCNP geometry

## Implementation status

The cylindrical through-hole operation is available in the session and Lua
APIs, the `heal-bore` command, and Qt. It fuses a bounded reconstruction of the
bore into each host and unifies same-domain faces. The acceptance fixture
exports two material cells bounded by seven planes. Deck readback probes both
materials in the former bore and clearance. The test also exercises rejection
of an overlapping neighbor, a stale revision, and a tight budget, plus undo,
replay, and healing an empty bore.

A trial on `BACK_PLATE_4_TBM_WCLL.1` in the extracted back-manifold assembly
from `DET-20522-A.stp` passed the local intersection checks. Reimport of the
trial STEP confirmed 3,801.33 mm³ of added volume and a reduction from 73 to
49 CAD faces. Exact shatter exported both versions of the isolated plate
with identical conversion settings. With `--keep-union-cells`, both decks
have one material cell, and healing reduces the number of written surface
cards from 115 to 111 with the bounded curved-cell exporter. Each written
deck also matched its corresponding CAD solid at 8,192 readback probes.
Both exports passed the geometry overlap gate. The
subassembly was used for the local CAD intersection check.

The placed-manifold trial identified the same bore as faces 3.14 and 3.15
of the fourth back plate. Its 22 mm diameter matches the bore of
`BZ_INLET_PIPE_TBM.1`, which meets the plate at the rim. With the complete
plate and inlet pipe present, before and after MCNP exports each used two
cells. All 16,384 occupancy probes per deck and 1,017 targeted paired probes
matched the CAD. The added host material closes the inlet over 10 mm while
leaving the pipe wall intact. Preserve this passage for the operating model
unless the analyst explicitly approves closure. The pair is a regression
case for distinguishing overlap-free filling from passage preservation.
A real hardware-removal trial and full-manifold MCNP comparison remain open.

## First release

An analyst selects a straight cylindrical through-hole, its host or hosts, and any hardware approved for removal. csgify closes the bore in each host, preserves each host's material and density, and suppresses the selected hardware in one reversible edit. The same operation works on an empty bore. The fill belongs to the host and contributes zero standalone MCNP cells. The analyst decides which features are unimportant for transport.

The first release covers one plate or two plates sharing a planar interface, with unambiguous bore limits in each plate. Start with the session API and an end-to-end fixture, then expose the same operation in Qt. Implement this work in csgify using the existing OCCT and libalea interfaces.

For a comparable export, require the material-cell count to stay level or fall. Record a simplification benefit only when the cell count or referenced surface count actually falls. If the input cannot yet emit, the analyst can review a geometrically certified CAD edit, with the MCNP benefit explicitly marked unverified until a comparable baseline exists.

## Implementation sequence

1. **Establish the export benchmark.** Build a STEP fixture with two rectangular plates of different materials, a cylindrical bore through both, and a removable bolt with radial clearance. Record the material and density of each body, the interface plane, bore radius, plate thicknesses, and baseline deck. Count material cells separately from domain and graveyard cells. Count distinct referenced surfaces in the written deck. Run both versions with identical domain and conversion settings.

2. **Recognize one physical feature.** Extend the face analysis in `src/hole_fill.cpp` to group adjacent coaxial patches of the same bore, including STEP faces split at a seam. Determine the end loops from the trimmed host geometry. Preserve separate holes that share an axis but have different axial intervals. Bind the proposal to occurrence IDs, face geometry, and document revision. Show the proposed hosts and hardware for analyst review. Return a specific reason when a branch, interrupted wall, protected passage, or ambiguous end prevents healing.

3. **Produce healed host geometry in a trial model.** Try OCCT face suppression using `BRepAlgoAPI_Defeaturing`. For the supported cylindrical case, a fallback may fuse a bounded reconstruction of the bore into each host and unify same-domain faces. Derive each host's fill extent from its own end loops and interface. Suppress the selected hardware in that trial. Preserve host occurrence identity, placement, material, and density. Route each healed B-rep through normal analysis, decomposition if needed, STEP export, and CSG emission. Verify that the emitter uses the healed shape and that no helper body becomes a cell.

4. **Certify ownership and account for changed material.** Independently construct the intended fill region from the original bore radius, end planes, and host boundaries. Measure both the missing volume inside that region and any added volume outside it. Check the healed hosts against one another and nearby active bodies with OCCT volume intersections. Shared faces are valid. An unknown Boolean result, a residual above numerical tolerance, or a displaced protected interface blocks apply. Report host gains, hardware losses, and clearance filled separately. Use the existing approximation ledger and explicit analyst budgets. Count a removed fastener once even when it crosses multiple hosts.

5. **Make preview and apply one session operation.** Preview on an isolated revision and run the existing exporter to measure material cells and referenced surfaces before and after. For a large assembly, offer local trial export with a clearly labeled scope. Mark an unavailable baseline as unknown. Recheck the revision and policy on apply, and commit all hosts, hardware suppression, material accounting, and history together. Exercise failure on the second host, stale preview, retry, undo, and recipe replay. Use the existing session, local-overlap, inventory, and replay paths. Retain the full production overlap check on final export.

6. **Expose the workflow and qualify real occurrences.** Add CLI and Lua proposal/apply entry points and a Qt action, **Remove hardware and heal hosts**, with an empty-bore option. Show removed hardware, added host material colored by owner, protected boundaries, and export counts. Pilot on a bolted joint from `DET-20522-A.stp`, including the neighboring hosts and occupied space. Review repeated hardware by definition, then validate the surroundings of each selected occurrence independently. Report the number successfully healed, reasons for rejection, material changes, runtime, and local versus assembly export results.

## Release acceptance

| Case | Required evidence |
|---|---|
| Two plates, two materials, bolt and clearance | Exactly two material cells in the fixture export. No plug cell or referenced bore cylinder. Each host gains π × bore radius² × its plate thickness within numerical tolerance. Hardware loss is reported separately. Read back the deck and check material ownership on both sides of the interface and in the former clearance. |
| Empty bore or split cylindrical faces | One selectable feature per physical bore. Healing gives the same host geometry with or without a seam. |
| Neighbor intrudes near one end | Reject the edit and identify the intersecting neighbor even when the bore midpoint is clear. |
| Intentional gap between plates or protected coolant passage | Preserve the gap and passage. Reject ambiguous ownership. |
| Budget exceeded, second host fails, or preview becomes stale | No partial edit or ledger charge. Undo restores the original accepted state. Replay reproduces material volumes and deck counts. |

## Subsequent shape simplification

After the through-hole fixture passes and a real joint is reviewed, extend the same trial, ownership, and export checks to blind holes, counterbores, chamfers, and fillets. For each feature family, add an accepted fixture and one where suppression would damage a neighboring interface. Rank candidates by measured reduction in MCNP surfaces and cells alongside the material-volume change. Start batch approval only after individual occurrences can be validated and audited.
