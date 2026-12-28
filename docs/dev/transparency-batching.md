# Transparency batching and overdraw capping

Technical reference for `REN-29`. Scheduling and acceptance stay in
`docs/dev/roadmap/modern-rendering.md`.

Both features are off by default and act on BSE particle surfaces only.

| CVar | Default | Meaning |
|---|---|---|
| `r_transparencyBatching` | `0` | sorts particles of all emitters together and merges equal draws |
| `r_transparencyOverdrawCap` | `0` | keeps the nearest layers per screen tile and optical stream |
| `r_transparencyMaxLayers` | `8` | layers kept per tile and stream |
| `r_transparencyTileSize` | `64` | tile edge in pixels; the default doubles at 1440p and triples at 4K |
| `r_transparencyMinTileCoverage` | `0.20` | smaller particles are never dropped |
| `r_transparencyOpacityCutoff` | `0.96` | smoke this opaque ends a tile early |
| `r_transparencyCapSkip` | `1` | leaves a view uncapped while capping it would not repay its CPU time |
| `r_showTransparencyOverdraw` | `0` | `1` draws the tile heat map, `2` prints statistics |

`rendererTransparencyStatus [verbose|capture]` prints the last view's numbers.
`capture` writes the next view's primitives to `transparency/quads_<frame>.tbq`
under the save path.

## Files

- `src/renderer/TransparencyBatchCore.h` is the backend-neutral algorithm. It
  knows nothing of the engine and is tested natively.
- `src/renderer/TransparencyBatchSimd.h` holds the four-wide vector types
  (SSE2, NEON and scalar) and the AVX2 runtime check.
- `src/renderer/TransparencyBatch.cpp` reads and rewrites the draw surface list.
  It runs once per view after `R_SortDrawSurfs`, in front of both backends.
- `src/renderer/TransparencyBatchCapture.h` is the capture file format.

## Stages

1. **Gather.** The surfaces are split into quads from their indexes alone.
   Vertices are only read for their positions and opacity.
2. **Project** (`ProjectTransparencyPrims`). Each primitive gets its screen
   outline, depth and tile range. Ranges may run on separate threads.
3. **Estimate** (`EstimateTransparencyCap`). Tile rectangles are added into a
   difference array, whose prefix sum is the layer count of every tile. That
   gives the peak, the expected saving, and whether capping can drop anything.
4. **Plan** (`PlanTransparencyBatches`). Primitives are radix sorted by depth
   and visited front to back. Every stream keeps one bit per tile for "full" and
   a bit-sliced counter per tile, so a whole row of tiles is updated with a few
   integer operations. A primitive whose tiles are all full is rejected before
   its edges are computed.
5. **Emit.** Only survivors are written, straight into frame memory.

Tile coverage, the separating-axis test and corner evaluation have scalar,
four-wide and (for the tile test) AVX2 versions. They perform the same
operations in the same order and use no fused or approximate instructions, so
their output is bit-identical. `openq4-transparency-batch` compares the emitted
streams byte for byte. Keep it that way: a difference would make a demo, a
second eye or a bug report depend on the CPU.

`BatchConfig_t::exactTileStats` counts every layer over every tile. That is only
needed for display and turns the early reject off, so it follows
`r_showTransparencyOverdraw`.

## When capping is skipped

`r_transparencyCapSkip` compares the expected fill saving, priced per pixel by
GPU class, with the expected CPU cost.

- A view that is not being capped is judged from about 192 of its primitives.
  Without batching its surface list stays untouched.
- Capping starts when the saving is 1.5 times the cost, and stops after 60
  frames in a row below 0.75 times.
- `canDrop == false` proves that capping would change nothing. Such a frame is
  always skipped.

Capped and uncapped pictures differ, so neither change happens at once. Capping
starts with a layer limit that no tile reaches, which is the uncapped picture,
and sheds `1 + extra / 16` of the farthest layers per frame until it reaches
`r_transparencyMaxLayers`. It stops the same way in reverse. Every frame in
between is an ordinary capped picture with a higher limit. While the limit is
raised, dense smoke does not hide the emissive layers behind it, because it
would hide some that the configured limit shows.

The second eye and the subviews of a frame follow its first main view.

## Checks

- `openq4-transparency-batch` (Meson test) covers the algorithm, vector parity,
  a direct model of the cap, the estimate, the fade and threaded use.
- `openq4-transparency-batch-benchmark [--iterations N] [capture.tbq ...]` times
  every stage and vector level on synthetic sets and on captures.
- `tools/tests/renderer_transparency_batch.py` runs the live checks. See its
  `--help` for the cases.
