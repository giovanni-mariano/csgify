# csgify Analyst Manual

Use these exercises to prepare STEP geometry, review simplifications, and check the MCNP cells written by csgify. Each example includes downloadable inputs, pictures derived from the STEP geometry, commands, and measured outputs.

| Example | What you will check |
| --- | --- |
| [Fill a pipe with water](examples/fill-pipe.md) | Add one fluid cell, confirm that it stops at the pipe ends, and reconcile the modeled water and steel volumes. |
| [Remove a bolt and heal its hosts](examples/heal-joint.md) | Remove one fastener and assign the former bore volume to the two plates without creating a fill cell. |
| [Decompose a non-convex solid](examples/decompose.md) | Partition an L-shaped solid into two convex pieces, then export their union as one MCNP cell. |

## Set up the exercises

1. Use a local build of csgify. Run `csgify --version` to confirm that the CLI works. In this checkout, use `./build/csgify` from the repository root if the workspace launcher is available. Use the absolute path to your executable when working from the examples directory.
2. For Qt instructions, run `csgify viewer-check` and look for `qt6_viewer true` and `status available`.
3. Create a separate working directory for each example and save its downloads there under the filenames shown. Run the commands from that directory.

The examples use millimetres in STEP and centimetres in MCNP. The `inventory` command reports cm³. Negative density on an MCNP cell card denotes mass density in g/cm³. These exercises end at geometry verification. For a transport calculation, supply the material compositions, operating model and transport inputs, and verify the integrated domain coverage.
