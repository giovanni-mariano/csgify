# Remove a bolt and heal its hosts

Two 20 × 20 × 5 mm plates share a planar interface. A 2 mm radius through-hole passes through both plates and contains a 1.4 mm radius cylindrical fastener. In this exercise the fastener and clearance are approved for removal from the model. The lower and upper plates must retain their own material assignments as they absorb their respective parts of the bore.

<figure markdown="span">
  ![Matched section views of a two-plate joint. Before, the center bolt and two narrow clearance gaps cut across the blue lower and green upper plates. After, both plate sections are continuous and still meet on the original interface.](../assets/heal-joint.png)
  <figcaption>Sections at y = 10 mm through the bolt axis. Each plate grows to fill the bore on its own side of the interface.</figcaption>
</figure>

Save [two-plate-joint.step](../files/two-plate-joint.step) and [joint-materials.json](../files/joint-materials.json). This is a synthetic fixture with illustrative densities.

!!! important "Check what the bore connects before approving a fill"
    In the placed WCLL back-plate trial, a proposed fill touched the neighboring inlet pipe and produced zero solid overlap. It still plugged the inlet. Trace adjacent openings and keep required passages open, including when the volume change fits your budget.

## Inspect, preview, and apply

First inspect the joint and write a baseline deck with the material map.

```sh
csgify inspect two-plate-joint.step --report joint-inspect.json
csgify decompose-apply two-plate-joint.step --out joint-before.i \
  --material-map joint-materials.json --keep-union-cells \
  --out-step joint-before-exported.step --report joint-before.json
```

| Part | Solid | Cylindrical bore wall | Material |
| --- | --- | --- | ---: |
| Lower plate | `solid:1` | `face:1.7` | 7 |
| Upper plate | `solid:2` | `face:2.7` | 8 |
| Bolt | `solid:3` | | 9 |

=== "CLI"

    Run the command without output paths to preview it. The 5% document budget covers the total change. The 100% per-body budget allows the entire selected fastener to be removed.

    ```sh
    csgify heal-bore two-plate-joint.step --face face:1.7 --face face:2.7 \
      --remove solid:3 --material-map joint-materials.json \
      --approx-volume 5% --approx-body-volume 100% --keep-union-cells
    ```

    After reviewing the changes, apply the same operation and save the STEP, MCNP deck, and decision log.

    ```sh
    csgify heal-bore two-plate-joint.step --face face:1.7 --face face:2.7 \
      --remove solid:3 --material-map joint-materials.json \
      --approx-volume 5% --approx-body-volume 100% --keep-union-cells \
      --out-step joint-after.step --out joint-after.i --log joint-decisions.jsonl
    ```

=== "Qt"

    ```sh
    csgify view two-plate-joint.step --material-map joint-materials.json --keep-union-cells
    ```

    1. Ctrl-select both plates in the assembly tree and click **Heal bore…**.
    2. Select the cylindrical bore wall for each host and choose the bolt (`solid:3`) under **Hardware to remove**.
    3. Enter **5%** for **Document volume budget** and **100%** for **Per-body volume budget**.
    4. Click **Preview healing** and check each host gain, the bolt removal and the remaining clearance to fill. Click **Apply healing** when satisfied. The assembly tree should then show the two plates. Use the CLI commands on the other tab to reproduce the written decks and decision log.

    ![The csgify Qt healing preview lists both cylindrical faces, the selected bolt, the two volume budgets, and the measured changes for all three bodies.](../assets/joint-healing-preview.png)

## Compare the written decks

```sh
csgify check-geometry two-plate-joint.step --deck joint-before.i
csgify check-geometry joint-after.step --deck joint-after.i
```

| Measurement | Result |
| --- | ---: |
| Added to each host | 62.832 mm³ |
| Bolt volume removed | 61.575 mm³ |
| Previously empty clearance filled | 64.089 mm³ |
| Written MCNP cells | 3 → 2 |
| Written MCNP surfaces | 17 → 7 |
| Readback mismatches before | 0 / 24,576 |
| Readback mismatches after | 0 / 16,384 |

The host gains sum to the removed bolt volume plus the clearance. In the written after-deck, the two cells carry the original plate materials and densities, with their common plane at z = 0.5 cm. The after-deck has zero additional fill cells. The preview reports 29 → 12 surfaces in the internal CSG build. Export prunes unused surfaces, giving the written counts of 17 → 7 above. If the preview shows a different body or volume change, verify the face and hardware selections before applying.

[Baseline deck](../files/joint-before.i) · [Healed STEP](../files/joint-after.step) · [Healed deck](../files/joint-after.i) · [Preview output](../files/joint-preview.txt)
