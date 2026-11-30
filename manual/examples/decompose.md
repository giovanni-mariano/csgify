# Decompose a non-convex solid

A 10 × 10 × 10 mm block has a 5 × 5 mm corner cut out through its full depth. The re-entrant corner prevents a single intersection of planar half-spaces from representing the whole part. This exercise partitions the solid exactly and exports the pieces together as one MCNP union cell.

<figure markdown="span">
  ![Matched plan sections of an L-shaped block. Before, the L is one blue CAD solid. The decomposition shows blue and green rectangular pieces meeting on an internal edge, with the same L-shaped exterior and the same empty notch.](../assets/decompose.png)
  <figcaption>Sections at z = 5 mm. The two colors on the right distinguish CAD pieces in the partition.</figcaption>
</figure>

Save [l_shape.step](../files/l_shape.step).

## Identify the conversion blocker

```sh
csgify inspect l_shape.step --report l-shape-inspect.json
```

For this input, inspection exits with a geometry diagnostic named `nonconvex_solid_requires_decomposition` and still writes the report. The report lists one original solid, `solid:1`, with 750 mm³ of volume and eight planar faces. Use the report to distinguish a non-convex solid from a solid that also has unsupported surfaces.

## Export the partition and the union

```sh
csgify shatter l_shape.step --out l-shape.i --all --keep-union-cells \
  --out-step l-shape-partition.step --report l-shape.json
```

Open the original and the partition with the Qt viewer to inspect the external shape and the internal partition.

```sh
csgify view l_shape.step
csgify view l-shape-partition.step
```

Expect two CAD pieces of **500 mm³** and **250 mm³**. The deck contains **one cell** and **eight written surfaces**. The `:` in the cell region joins its two branches by Boolean union.

## Compare against the source geometry

```sh
csgify check-geometry l_shape.step --deck l-shape.i
```

Expect **zero mismatches across 8,192 comparisons** against the original STEP, with both occupied and empty points sampled. The corner stays empty, and the CAD volume stays at 750 mm³. The emitted cell has placeholder material ID 1 and zero density. Geometry readback checks occupancy and multiplicity. The decomposition report records the volume conservation of the CAD partition.

[STEP partition](../files/l-shape-partition.step) · [Example deck](../files/l-shape.i) · [Readback output](../files/l-shape-probes.txt)
