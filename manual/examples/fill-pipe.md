# Fill a pipe with water

The input is a 40 mm long steel tube with an inner radius of 6 mm and an outer radius of 10 mm. STEP contains just the annular wall. Create a separate water solid that fills the inner cylinder between the two end planes.

<figure markdown="span">
  ![Matched longitudinal STEP sections. The original shows a steel wall and empty bore. The edited section shows a water region inside the same steel wall and between the same two ends.](../assets/fill-pipe.png)
  <figcaption>Longitudinal sections through the original and filled STEP files at y = 0 mm.</figcaption>
</figure>

Save [pipe.step](../files/pipe.step), [pipe-materials.json](../files/pipe-materials.json), and [pipe-expected.json](../files/pipe-expected.json). The material map assigns steel to material 12 at 7.85 g/cm³. This exercise assigns water to material 7 at 0.997 g/cm³.

## Inspect and fill

=== "CLI"

    Inspect the pipe. The report identifies `solid:1` as the wall.

    ```sh
    csgify inspect pipe.step --report pipe-inspect.json
    ```

    Generate the two STEP bodies and write their MCNP cells from the same inputs.

    ```sh
    csgify fill-pipe pipe.step --host solid:1 --material 7 \
      --density-g-cm3 0.997 --material-map pipe-materials.json \
      --out-step filled-pipe.step
    csgify fill-pipe pipe.step --host solid:1 --material 7 \
      --density-g-cm3 0.997 --material-map pipe-materials.json \
      --out filled-pipe.i
    ```

=== "Qt"

    ```sh
    csgify view pipe.step --material-map pipe-materials.json
    ```

    1. Select the pipe wall in the assembly tree and click **Fill bore…**.
    2. Select **New material…** and enter material number **7** and mass density **0.997 g/cm³**.
    3. Click **Preview fill**. Check the axial section, the two caps, and the liquid volume of about **4,523.89 mm³**. Click **Apply fill**. The water body appears beneath the pipe in the assembly tree.
    4. Open **Material inventory…**. Use **Load expected volumes…** to open `pipe-expected.json`, inspect the differences, and use **Export CSV…** to save the result. Use the CLI commands on the other tab to reproduce the STEP and MCNP artifacts with the same inputs.

## Reconcile the material volumes

```sh
csgify inventory pipe.step --material-map pipe-materials.json \
  --expected pipe-expected.json > pipe-before.csv
csgify fill-pipe pipe.step --host solid:1 --material 7 \
  --density-g-cm3 0.997 --material-map pipe-materials.json \
  --inventory --expected pipe-expected.json > pipe-after.csv
csgify check-geometry filled-pipe.step --deck filled-pipe.i
```

The expected water volume is π × 6² × 40 ÷ 1,000 = **4.523893 cm³**. The steel volume is π × (10² − 6²) × 40 ÷ 1,000 = **8.042477 cm³**.

| Material | Before (cm³) | After (cm³) |
| --- | ---: | ---: |
| Steel, 12 | 8.042477 | 8.042477 |
| Water, 7 | 0 | 4.523893 |

The after-inventory has a material-total row and a circuit row for water. The circuit row is a breakdown of the total. The written deck has two cells, carrying materials 12 and 7 with mass-density fields `-7.85` and `-0.997`. Readback found **zero mismatches across 16,384 comparisons** and an interior point in each body. The volume check tests the intended contents. Readback separately checks whether the written deck matches the *filled* CAD.

[Filled STEP](../files/filled-pipe.step) · [Example deck](../files/filled-pipe.i) · [Inventory CSV](../files/pipe-after.csv)
