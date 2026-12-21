# Fog intervals: playable renderer GPU scorecard

Success criterion: lower median whole-frame GPU interval than reconstructed pre-rewrite in all eight saved games at each of three settings, without turning down rendering quality. The [December 1 integration scorecard](renderer-playable-integration-20261201.md) was 21/24 on its first pass. This follow-up targets that regression, not dynamic shadows.

## What changed at fc9509ec

The corrected fog previously wrote a 32-depth-step curve for every optical ray in a common-color view. A wall or particle then evaluated four neighboring curves at its own depth. Most rays crossed a fog boundary only once or twice.

The field producer now recognizes up to two occupied **intervals**, even if the ray starts in fog, visits two rooms with different densities, or starts at a clipped portal. The fragment shader evaluates length inside each interval at the actual receiver depth. It still interpolates the four neighboring rays and still traces the boundary where they disagree strongly. This is not fogging a resolved pixel with a single depth.

Rays with too many crossings, inconsistent winding or overlapping sheets are tagged for the **existing corrected curve**. A second compute dispatch fills only those columns, before any fragment reads them. Nothing is dropped or truncated. Views with more than two candidate media, mixed colors, or non-normalized color keep the previous field. The separate display-fog projection also keeps its own input representation. `-scene-fog-depth-field` selects the preceding dense representation for comparison.

The interval headers add 16 bytes per optical column: 0.88 MiB at 320×180, independent of SSAA. The curved fallback retains its former precision and allocation. No readback or CPU construction is added to a gameplay frame. A separate capture-only audit compares sampled GPU values to CPU boundary integration.

## Why the overflow path matters

In save 007, the first implementation cut field construction from ~0.088 to ~0.030 ms but redirected excess crossings to geometry traversal at every affected screen fragment. Only 1,780 of 57,600 optical columns overflowed, yet the SSAA2 whole-frame median **rose** from 0.898 to 1.076 ms. Reconstructing those curves once per column instead brought the prototype to 0.833 ms. A sampler-only rearrangement had moved the same baseline to 0.892 ms. These are development measurements; they are not the final old/new comparison.

## Benchmark protocol

RX 6600; 1280×720 output, per-pixel lighting, headlight on, uncapped, render thread pinned to logical CPU 2. Private copies of the same eight saves and pilot, matching old/new game assets. Only one game ran at a time on an inactive desktop. Native: SSAA1/MSAA0, no AO/bloom/blur. SSAA2: same effects off. Full: SSAA2/MSAA4, AO, bloom and combined motion blur. Shadows off, as on the previous scorecard.

Each executable restored the save, ran 1,500 deterministic 1/60 steps with seed 12345, and saved the final image. Per-run GPU median uses distinct completed query serials reported in gameplay frames 400–1199. Run order alternates by save/preset; difficult cases are repeated with the order reversed. These are whole GPU intervals, including possible submission gaps, not hardware utilization, total FPS, or performance on another GPU.

Baseline: reconstructed `bfb59647`, SHA-256 `A6286E9315A60F3C93B3A764C93A808B8FA385924ADDFACE1B573433374F3DA4`. Tested clean x64 Release `fc9509ec`, SHA-256 `0B906DC8320ADDEF6D522747ECAA8CB1A8AB66E0F8D74F9D63F4A7B7E8117B17`. The private playable copy has that same hash.

To reproduce the full preset, set `DESCENT3MASTERED_FRAME_PERF_LOG` to the run's TSV filename and launch on the private capture desktop with the following arguments (substitute the runtime, slot and output). Use `-nomotionblur -noao -nobloom` and `-msaa 0` for the other presets. For visual QA only, `-scene-fog-exact` is the independent reference, not the benchmark configuration.

```text
-background -windowed -nosound -nomusic -readonlysettings -setdir RUNTIME -pilot Jeff
-loadgame SAVE -capture-frame 1500 -capture-dt 0.016666667 -capture-seed 12345
-capture-output PNG -render-resolution 1280 720 -perpixellighting
-ao -bloom -motion-blur-new -ssaa 2 -msaa 4 -limitframe 0 -capture-headlight
```

## Image and numerical gates

All three renderer contract tests passed. Native screenshots for saves 000, 003, 004, 005 and 006 on the development build matched the integrated parent exactly. For the quality comparisons below, the oracle traces fog against the actual volume geometry at each receiver. Values are mean absolute RGB errors in 8-bit code units, **not** differences against pre-rewrite lighting.

| Capture | Previous corrected field vs exact | Release interval field vs exact | Max channel change vs previous |
|---|---:|---:|---:|
|001, 1440p SSAA2/MSAA4/AO/bloom|0.05885|0.04804|2|
|002, same, Novak wall|0.04943|0.03467|2|
|007, same|0.01384|0.01077|2|
|Corrected ceiling connector, 720p AA, moving|0.04255|0.03332|2|

The smooth wall crop's mean green error fell from **0.1383 to 0.0897**. With the ceiling fix deliberately disabled to expose the original hard edge, four moving frames had lower error against exact; mean absolute temporal residual for the three frame pairs fell from **0.0545/0.0564/0.0565** to **0.0442/0.0465/0.0475**. The largest channel error against exact was 8/255 in both versions. This is evidence for these views, not a guarantee that all possible fog is free of shimmer.

The GPU field audit also compared samples between depth knots with CPU ray integration. 001 had 102 repaired columns out of 57,600, worst sampled occupied-depth error 0.000000060; 007 had 1,780 out of 57,600, worst 0.000164. These were separate captures, not scorecard timings.

## Release measurements

The development sweep was 24/24 and its six reversed fog pairs all won. **Do not substitute those timings for the clean release.** Its first sweep was 23/24 and the six immediately repeated fog pairs were 6/6. The exception was 001 full: **3.4585 → 3.5175 ms** originally, then **3.5285 → 2.9885 ms** in reverse order. During the first new run, medians for successive 100-frame blocks went from ~3.95 to ~3.29 ms; the old run stayed near 3.45 ms. The cause of that timing variation was not established.

In two separate 001 full diagnostic captures, GPU time broke down into **0.359/0.358 ms** particle shading, **0.127/0.126 ms** composition, and **0.405/0.405 ms** full-resolution edge repair. None of those passes were removed, nor was ambient occlusion reduced, to obtain a benchmark win.

### First complete release sweep: 23/24

Pre-rewrite → release, median GPU milliseconds; lower is better.

| Save | Native GPU | SSAA2 GPU | Full GPU |
|---|---:|---:|---:|
|000|0.3005 → 0.1250|0.6615 → 0.3630|2.7250 → 1.5250|
|001|0.7790 → 0.5250|1.4740 → 1.2230|3.4585 → 3.5175|
|002|1.6770 → 0.3080|1.9000 → 0.7580|3.5555 → 2.3450|
|003|0.5445 → 0.2450|1.0520 → 0.6050|3.2160 → 1.9230|
|004|0.3340 → 0.1430|0.7980 → 0.4610|2.8080 → 1.7140|
|005|0.2320 → 0.1070|0.5450 → 0.3150|2.5995 → 1.5080|
|006|0.3100 → 0.1470|0.7350 → 0.3740|2.8260 → 1.6730|
|007|0.3880 → 0.3220|0.8830 → 0.7660|3.0700 → 2.6095|

### Second complete release sweep: 24/24

Fresh processes for all 24 pairs, with renderer order reversed in each cell. No changes to code, settings, sample window or acceptance rule. Across the 24 cases, the median percentage reduction was **42.1%**, with gains from **5.5%** (001 full) to **82.7%** (002 native). Native CPU render medians also beat pre-rewrite in all eight saves in both release sweeps.

| Save | Native GPU | SSAA2 GPU | Full GPU |
|---|---:|---:|---:|
|000|0.2970 → 0.1260|0.6630 → 0.3640|2.4990 → 1.5350|
|001|0.9830 → 0.5210|1.7540 → 1.1780|3.1730 → 2.9970|
|002|1.7805 → 0.3080|1.8470 → 0.7540|3.5995 → 2.2880|
|003|0.5520 → 0.2450|1.0500 → 0.6040|2.9485 → 1.9060|
|004|0.3320 → 0.1430|0.7980 → 0.4570|2.5380 → 1.7070|
|005|0.2330 → 0.1070|0.5410 → 0.3150|2.3730 → 1.4410|
|006|0.3070 → 0.1470|0.7260 → 0.3720|2.5260 → 1.6620|
|007|0.3860 → 0.3220|0.8790 → 0.7650|2.7955 → 2.3810|

Two further full-effects 001 pairs, in old/new/new/old order: **3.1685 → 2.9880 ms**, **3.1810 → 2.9980 ms**. Altogether, 001 full won four of five paired comparisons of the clean release, including the entire reverse sweep; it did not win every individual run. The other 23 cases won both complete sweeps.

Private evidence: `C:/tmp/d3mirror1117/fog24dec` (frame TSVs, capture logs, `matrix-shipA.json`, `matrix-shipB.json`, `matrix-confirmB.json`, and `confidenceA/B.json`). No protected Candidate install was updated.
