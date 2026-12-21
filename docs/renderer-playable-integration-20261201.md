# Playable renderer integration — December 1, 2026

Game revision `d19b524c` combines playable room shadows (`030ed730`) and the corrected fog field (`0f27d66c`). The ceiling connector correction and banding fix are on by default. Dynamic shadows are still optional; the separately switchable display-resolution fog projection is not the default. The ordinary launcher and the shadows launcher both use the same executable.

## What was checked

- Built x64 Release, then tested the **packaged** executable. All three renderer contract tests passed. The private playable folder has its own executable, both freshly built game archives, pilot and saves. Neither Candidate installation was used.
- Novak save 002 at 2560×1440 (SSAA2/MSAA4, AO and bloom) and the moving ceiling-connector restore at 1280×720: all RGB pixels matched both the fog parent on the same runtime and its archived reference images. This preserves the prior banding fix; it is not a claim that every gradient in the game is band-free.
- Mirror save 006: four consecutive frames during a turn after firing a flare. All four cockpit frames matched the corrected-fog parent. All four chase-camera frames matched the playable parent with shadows off, and again with them on. The fog parent predates the chase camera; its chase-switch output is a cockpit image and is **not** a valid comparison.
- Room casting on/off controls: 5,346 darkened pixels in the stalactite wall region; 36 stipple pixels on the flare host; 12,334 occluded pixels behind the rock; 29 outline pixels on the tunnel walls. All four regression bounds passed. The captures show a pointed shadow reaching across the neighboring wall; the control keeps the same lamp and geometry.
- Five of the six room-shadow images were pixel-identical to the playable parent, including the normal flare. The model-only diagnostic flare differed in 115 of 921,600 pixels, all within a 27×29 rectangle on the bright flare itself; the difference reproduced against a fresh parent capture. Do not read this as pixel identity for every shadow control.
- Enabled shadows, the headlight, scalar fog and opt-in fog projection together in the 1440p Novak shot. Compared with shadows and the same corrected fog without projection, no RGB channel changed by more than 2/255. The shader sampled 497,961 receivers, reused 115,030 records and reported zero missed boundary repairs or over-budget transmission errors. The default is still unprojected fog.

## Timing protocol

Eight canonical save files, each restored by each executable with identical pilot data, seed 12345, 1/60 simulation timestep and headlight on. Processes ran one at a time on a non-interactive Windows desktop, uncapped, render thread pinned to logical CPU 2. Output 1280×720; native and SSAA2 disable MSAA/AO/bloom/blur. Full uses SSAA2, MSAA4, AO, bloom and combined motion blur. No scene inspection, projection experiment or dynamic shadows. Actual settings, restore and capture completion were checked in each log.

Each process ran 1,500 frames. The GPU number is the median of distinct completed GPU interval serials reported in gameplay frames 400–1199; a late query can be reported by more than one gameplay frame. CPU is the median render-thread interval over those 800 frames. Neither measures total FPS. Pair order alternates by save and preset. Both fog-heavy saves and any other slow or within-5% result get a reverse-order pair.

The baseline is **reconstructed pre-rewrite** `bfb59647` (executable SHA-256 `A6286E9315A60F3C93B3A764C93A808B8FA385924ADDFACE1B573433374F3DA4`, game archive `6D8011DF08046995C8ED4DFA8911CBF91725883B47161153407317BD90B40775`). Integrated executable SHA-256 `7CAFF68AC41D1E8F2DAB7EA2DACCBCC532E3FD1BACBD27B88FD23AEAC0BFB305`; game archive `3524C6A189CE9CC0E484FA01AB3BA05197D439EE7BAB12A6EDECA79C4F237706`. The baseline did not have the corrected Novak ceiling; this is a comparison of playable outputs, not identical fog algorithms.

## Fresh RX 6600 scorecard

Median milliseconds, pre-rewrite → integrated; lower is better. GPU columns are whole-frame GPU intervals, including gaps in submission, not hardware-busy time. The CPU column is render-thread time at native resolution, **not** an additional cost to add to the GPU column.

| Save | Native GPU | SSAA2 GPU | Full GPU | Native CPU render |
|---|---:|---:|---:|---:|
|000|0.2990 → 0.1250|0.6700 → 0.3620|2.4810 → 1.5360|2.159 → 0.962|
|001|1.0795 → 0.6150|1.4335 → 1.4055|3.1890 → 3.1955|2.428 → 0.842|
|002|1.4090 → 0.3570|1.5265 → 0.8690|2.8550 → 2.4160|2.862 → 1.668|
|003|0.5460 → 0.2490|1.0430 → 0.6020|2.9640 → 1.9040|2.206 → 2.003|
|004|0.3290 → 0.1430|0.7980 → 0.4610|2.5250 → 1.7140|0.723 → 0.284|
|005|0.2320 → 0.1070|0.5420 → 0.3150|2.3640 → 1.5030|0.938 → 0.698|
|006|0.3060 → 0.1470|0.7395 → 0.3720|2.5230 → 1.6795|0.781 → 0.437|
|007|0.3860 → 0.3920|0.8790 → 0.8950|2.8030 → 2.5160|1.345 → 0.849|

The first sweep is 21/24 lower GPU medians and 8/8 lower native CPU render medians. The median native CPU reduction across saves is 43% (range 9–65%). No new long-frame or whole-game FPS claim follows from these medians.

### Repeat the close cases

| Save/preset | Reverse order (old → integrated) | Extra C | Extra D |
|---|---:|---:|---:|
|001 native|0.6780 → 0.6140|—|—|
|001 SSAA2|1.3995 → 1.4140|1.6645 → 1.4000|1.7280 → 1.3950|
|001 full|3.2110 → 3.2340|—|—|
|007 native|0.3920 → 0.3940|—|—|
|007 SSAA2|0.8930 → 0.8990|—|—|
|007 full|3.3900 → 3.5125|2.8070 → 2.5080|2.8070 → 2.8710|

19 cases won every time they were measured (18 were measured only once). Three lost both orders: 001 full, 007 native and 007 SSAA2, by **0.002–0.023 ms**. 001 SSAA2 won three of four; 007 full split two and two. The 007 full A/B images for each renderer were byte-identical while both renderers' GPU intervals moved appreciably. There is no basis to discard the slower repeat or certify a 24/24 win. The two 001 native pairs also show why a single old-renderer median should not be used to promise a specific percentage gain.

### Where did the margin go?

Same private runtime, shadows off throughout, two run orders; entries are the two GPU medians in ms. These runs are for comparing the three builds *within the group*, not against a baseline measured at a different time.

| Case | Playable parent, before fog merge | Corrected fog parent | Integrated |
|---|---:|---:|---:|
|007 SSAA2|0.840 / 0.842|0.900 / 0.903|0.899 / 0.900|
|001 full|3.951 / 3.732|4.049 / 4.029|4.007 / 4.092|

007 isolates the extra ~0.06 ms to the fog branch, not an additional penalty from merging in optional shadows. In 001 the two fog builds trade places; do not infer the cost of a particular shader instruction from these whole-frame timings.

A narrower before/after test in **007 SSAA2** held the ceiling correction fixed. In before/after/after/before order, the pre-banding-fix executable (`92b8d115`) measured **0.838, 0.839 ms** and the corrected executable (`0f27d66c`) **0.901, 0.898 ms**. This pins the ~0.061 ms increase to the banding-fix checkpoint, not to the ceiling correction. It doesn't distinguish field construction from sampling. The next optimization experiment should time those two GPU stages independently on this save, keeping the corrected wall and moving-roof references as image gates.

Local evidence (not needed to run the game): `C:/tmp/d3mirror1117/integrated1201` contains paired capture logs, frame TSVs, screenshots, matrix A/B/C/D, parent controls and the labeled image sheet. The private playable is `C:/tmp/D3Integrated1201`; no release install or shared branch was promoted.
