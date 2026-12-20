# Benchmark datasets

A benchmark dataset is one published observation campaign, transcribed into a JSON file in
`data/benchmarks/` so that the model can be compared against it traceably. This page describes the file
format, the rule that decides when a transcription is trusted, and every dataset that ships. How a dataset
is simulated is on [SatBench and the accuracy gate](satbench.md); the current numbers are on
[Results and known residuals](results.md).

## The format: `sat-light-sim-benchmark/1`

A file is a single JSON object. The loader (`loadBenchmark()` in `src/simulations/SatBenchmark.cpp`) rejects
a file whose `format` is anything else, whose `id` is empty, or whose `kind` is not `distribution` or
`differential`.

| Key | Contents |
|---|---|
| `format` | `"sat-light-sim-benchmark/1"` |
| `id` | stable identifier, the file stem by convention (`mallama2021_visorsat`) |
| `title` | one line |
| `kind` | `distribution` or `differential` (below) |
| `citation` | `authors`, `year`, `title`, `url` |
| `satellite` | `name`, `model` (a `data/satellite_models/<id>.json` stem, or `null` for none), `notes` |
| `magnitudes` | `band`, `atmosphere` (above or not), `reduction` (`1000 km`), `locator`; descriptive |
| `published` | the paper's printed statistics, each an object with a `locator` |
| `sampling` | how the observations were taken: `shell`, `period`, `sites`, `constraints`, `censoring` |
| `references` | differential only: `test` and `baseline`, the ids of two distribution files |
| `transcription` | `source`, `method`, `date`, `check`: how the numbers were read and how they were verified |
| `columns`, `observations` | individual measurements, when the paper publishes them |
| `gated` | optional, default `true`; `false` reports a miss without failing (below) |
| `ungated_metrics`, `ungated_note` | optional: metrics whose miss is reported as `known` without failing (below) |

### Published statistics and locators

Every printed number the comparison uses lives under `published`, keyed by what it is:

| Key | Meaning | Fields |
|---|---|---|
| `n` | number of magnitudes | `value` |
| `mean_m1000` | mean 1000-km magnitude | `value`, `uncertainty` (standard error) |
| `median_m1000` | median | `value` |
| `sd_m1000` | standard deviation | `value` |
| `phase_fit_linear`, `phase_fit_quadratic`, `phase_fit_cubic` | polynomial fit of \( m_{1000} \) against phase | `coefficients` (constant first), `coefficient_uncertainties`, `variable` (`phase_deg` or `phase_rad`) |
| `delta_mean_m1000` | differential: test mean minus baseline mean | `value`, `uncertainty` |

Each entry carries a `locator`, the section, table or figure of the paper the value was read from, so any
number can be checked against its source in a minute. When a value is not printed but follows from printed
ones, the locator says so and shows the arithmetic; for example a population size derived as
\( (\sigma / \sigma_{\bar m})^2 \) from a printed standard deviation and standard error is marked
`DERIVED`.

### Sampling

`sampling` is what lets a simulation draw its observations the way the paper drew them.

- `shell`: `alt_km` and `incl_deg` of the satellites observed, with a `locator`. Several papers do not state
  the inclination; the locator then names the operational shell it was taken from.
- `period`: `start` and `end` as ISO dates; `start` may be `null` when the paper does not state it (SatBench
  then uses a fallback date).
- `sites`: each observer with `name`, `lat_deg`, `lon_deg` (east positive), `instrument` and, where
  published, `count` (observations from that site). The word `visual` in `instrument` matters: the censoring
  rule applies only at visual sites. A site may also carry its own `sun_altitude_deg` and `min_elevation_deg`,
  which replace the file-level constraints for that site's draws (an instrument that follows high passes, or
  observes in a different twilight, than the visual observers).
- `constraints`: `penumbra_excluded`, `sun_altitude_deg` (`[min, max]`, the Sun's altitude at the observer in
  degrees), `min_elevation_deg` (a number) and a `note`. SatBench samples inside these limits. A `null` is an
  honest "the paper does not say", and SatBench then uses its own reported assumptions (Sun −18 to −6 deg,
  elevation ≥ 20 deg). A malformed value (not `null`, not a pair with min < max, not a number) fails the load.

Papers rarely state their observers' windows, so where a file gives one it is **measured**, and the
constraint's `note` says how: from the paper's own per-pass rows when it lists them (the 2.5 to 97.5 percentile
of the Sun's altitude in a replay of those passes), or from the same observers in another campaign. The windows
matter: a satellite seen with the Sun well below −18 deg is seen against a dark sky at a different phase angle
than one seen in bright twilight.
- `censoring`: visual observers report satellites they could not see. `limiting_mag_apparent` is the faintest
  apparent magnitude they could see, `not_seen_assigned_apparent` the magnitude the paper assigned to a
  satellite that was not seen, and `count` the number of such rows.

### Observations

When the paper lists its measurements, they are stored as arrays whose meaning is given once in `columns`:
`sat`, `day_2020`, `ops_days`, `phase_deg`, `m1000`, `source` (the observer) and `not_seen` (a censored row).
The loader recognises those names and ignores any other column. Two shipped files have observations:
Mallama (2021), 430 rows from its appendix, and Mallama et al. (2026) on Starlink V3, 118 rows. The other
papers publish summary statistics only, and their files say so in `transcription.check`.

**Rows with geometry.** The V3 paper prints, for every magnitude, the time and where the satellite and the
Sun stood. Its file keeps those as extra columns: `utc`, `sat_el_deg`, `sat_az_deg`, `mag` (apparent),
`height_km`, `sol_el_deg`, `sol_az_deg`, and three derived ones, `range_km`, `phase_deg` and `m1000`
(\( m_{1000} = \text{mag} - 5\log_{10}(\text{range} / 1000\ \text{km}) \)). The loader reads `sat`, `source`,
`phase_deg` and `m1000` from them like any other file. The rest fix each observation's geometry, so the
model can be evaluated at each one instead of over a simulated campaign; see
[Per-observation replay](#per-observation-replay).

### Kinds

- **`distribution`**: one population's magnitudes. Compared on mean and median (gated), standard deviation
  and phase slope (informational), and, when observations exist, phase-matched mean (informational) and
  phase-curve RMS (gated).
- **`differential`**: the published difference between two distributions, named in `references`. The test
  for a differential is the difference of two simulated means against the published difference. It isolates
  what differs between two designs from what they share: VisorSat and the original Starlink share a chassis
  and materials, so their difference tests the visor's occlusion, not the material calibration.

### `gated`

A file with `"gated": false` (and a `gated_note` explaining why) is run and reported like any other, and a
miss is printed as a failure, but it does not fail `SatModelTool` or the accuracy gate. This exists for a
dataset the model is known not to reproduce yet, so that the miss stays visible in every report rather than
the file being dropped. It is not a way to silence a regression: every ungated file is listed with its gap in
`KNOWN_RESIDUALS.md`. One file is ungated: Guowang during orbit raising.

`"ungated_metrics": ["phase_curve_rms"]` (with an `ungated_note`) is the narrower form: a miss of a listed metric
prints `known` and does not fail, while the file's other metrics stay gated. VisorSat uses it for its phase-curve
RMS (see [Results](results.md#starlink-visorsat-mallama-2021)). The Starlink V3 file lists `mean_m1000` and
`phase_curve_rms`: its calibration measure is the per-observation replay, and a simulated campaign over the
whole shell does not sample the particular passes the observers followed (see
[Results](results.md#starlink-v3-mitigated-mallama-et-al-2026)). Its median stays gated.

## The transcription-trust rule

A benchmark is only as good as its transcription. A digit read wrongly from a PDF table would turn the
comparison into a comparison against a typo, so a file is trusted only once it **reproduces its own paper**:

```bash
SatModelTool --benchmark data/benchmarks/mallama2021_visorsat.json
```

For a file with observations, `checkBenchmark()` (`tools/sat_model_tool/main.cpp`) recomputes from the rows
and requires:

| Check | Tolerance |
|---|---|
| observation count equals `n` | exact |
| censored rows equal `censoring.count` | exact |
| mean, median, standard deviation of \( m_{1000} \) | within 0.006 mag (half a unit in the printed second decimal, plus slack) |
| each published phase fit, refitted at the same degree and variable | the two curves within 0.02 mag at every whole degree over the observed phase range |

Fits are compared as curves rather than coefficient by coefficient because the coefficients of a polynomial
fit are strongly correlated: two fits can differ noticeably in each coefficient and still describe the same
curve.

A printed statistic that the rows can reproduce only more loosely is stored under another key, with the reason
in its locator, so that the check does not compare it. The V3 file keeps the paper's standard deviation as
`sd_m1000_printed` (0.52 printed; the 1000-km magnitudes derived from the rows give 0.527).

For a differential file the check is that the published difference equals the referenced files' published
means subtracted (within 0.006 mag). A summary-only file has nothing to recompute; the tool prints its values
with their locators and passes, and its `transcription.check` says it is summary only.

The VisorSat file reproduces \( n = 430 \), the 7 censored rows, mean 7.218 (printed 7.22), median 7.365
(printed 7.36), standard deviation 0.854 (printed 0.85) and both phase fits. When observations exist,
SatBench compares against the statistics recomputed from them, since they have been shown to match the paper
and carry more digits.

This check runs in the accuracy gate for every file, so a hand edit that breaks a transcription fails CI.

## The datasets

All campaigns are by A. Mallama and co-observers, most of them using visual observers with binoculars and the
Mini-MegaTORTORA (MMT9) robotic camera in the Caucasus; the Starlink V3 campaign is a video camera and one
visual observer. Magnitudes are above the atmosphere (differential photometry against nearby catalogue stars,
or extinction-corrected), in V or close to it.

| File | Citation | Satellite | Model | n | Published mean \( m_{1000} \) | Data | What it tests |
|---|---|---|---|---|---|---|---|
| `mallama2020a_original` | Mallama 2020, arXiv:2006.08422 | Starlink V1.0 (original, no visor) | `starlink_v1_0` | 830 | 5.93 ± 0.02 | summary | the bare chassis; held out of all fitting |
| `mallama2021_visorsat` | Mallama 2021, arXiv:2101.00374 | Starlink VisorSat | `starlink_visorsat` | 430 | 7.22 ± 0.04 | 430 rows | mean, median, phase curve; the visor size is fitted to its phase curve |
| `visorsat_vs_original` | Mallama 2021, Table 2 | VisorSat minus V1.0 | both | — | difference 1.29 ± 0.045 | differential | occlusion by the visor |
| `mallama2020b_oneweb` | Mallama 2020, arXiv:2012.05100 | OneWeb Gen1 at 1200 km | `oneweb` | 639 | 7.18 ± 0.03 | summary | a different bus and altitude; the MLI is fitted to this mean |
| `mallama2023_v2mini` | Mallama, Cole, Harrington & Maley 2023, arXiv:2306.06657 | Starlink V2 Mini, mitigated | `starlink_v2_mini` | 77 (derived) | 7.87 ± 0.09 | summary | SpaceX's mitigations: mirror film, black paint, limb-tracking arrays |
| `mallama2025_dtc` | Mallama, Cole, Respler & Harrington 2025, arXiv:2502.03651 | Starlink Direct-to-Cell, mitigated | `starlink_v2_mini_dtc` | 484 (derived) | 6.47 ± 0.06 | summary | held out; corroborates the V2 Mini materials at 360 km |
| `mallama2025_starlink_v15` | Mallama et al. 2025, arXiv:2507.00107, Table 1 | Starlink V1.5 | `starlink_v1_5` | 268 | 6.34 ± 0.05 | summary | the gen-1 mirror film and translucent backsheet |
| `mallama2026_amazon_leo` | Mallama, Cole, Respler & Harrington 2026, arXiv:2601.07708 | Amazon Leo, operational | `amazon_leo` | 758 | 6.81 ± 0.02 | summary | held out; a layout read from the authors' interpretation of imagery |
| `mallama2026_starlink_v3` | Mallama, Cole, McNaught & Harrington 2026, arXiv:2612.15623 | Starlink V3, mitigated, at 345 km | `starlink_v3` | 118 | 6.42 ± 0.05 | 118 rows with geometry | the nadir face of a Starship-class bus, whose lobe is fitted to these rows; mean and phase-curve RMS **not gated** |
| `mallama2025_guowang` | Mallama et al. 2025, arXiv:2507.00107, Table 1 | Guowang, orbit raising | `guowang` | 455 | 4.21 ± 0.04 | summary | **not gated**: unpublished hardware and attitude |
| `mallama2023_bluewalker3` | Mallama, Cole, Tilley, Bassa & Harrington 2023, arXiv:2305.00831 | BlueWalker 3, regular (nominal attitude) | `bluewalker3` | 298 (derived) | 3.09 ± 0.04 | summary | a large flat phased array; the face albedo is fitted to the same visual data |

### Notes on individual files

**Mallama 2020a (V1.0).** Six observers including MMT9, with per-site counts from the paper's Table 1. The
start of the period is not stated (the paper covers observations "through May 2020"). Selection limits are
not stated; the file gives measured ones: the visual sites Sun −24 to −10 deg and elevation ≥ 30 deg (as for
VisorSat), MMT9 its own Sun −33 to −11 deg and elevation ≥ 45 deg from its V1.0 tracks. It also prints a flat-panel fit (magnitude against the projected nadir area toward observer and
Sun), stored for reference and not compared.

**Mallama 2021 (VisorSat).** Two visual observers and MMT. The observations are the appendix's rows,
transcribed with the "not seen" rows (printed in red) flagged from the page images. The censoring rule:
visual observers' limit is apparent magnitude 8.0 and a satellite not seen is assigned 8.5. The site weights
in a simulation come from how many rows each observer contributed. The windows are measured: the visual sites
Sun −24 to −10 deg (the same observers' rows in the BlueWalker 3 campaign) and elevation ≥ 30 deg (at ≥ 15 deg the
sampler censors about 40% of the visual samples as not seen, where the table has 2.4%; at ≥ 30 deg about 1%);
MMT Sun −24 to −11 deg and elevation ≥ 45 deg (MMT follows high passes; the sampler's median elevation then
matches MMT's 56 deg). The file lists `phase_curve_rms` under `ungated_metrics`.

**Mallama et al. 2023 (V2 Mini).** Only the mitigated population is modelled; the model does not fly the
early, unmitigated attitude. The paper does not print the mitigated count, so `n` is derived from its
standard deviation and standard error. The per-observer counts split all observations, not only the
mitigated ones. 18 of 506 attempts were not seen (both populations).

**Mallama et al. 2025 (DTC).** The "late" observations, after SpaceX adjusted the attitudes to dim the
satellites. The observer list and split are not published: MMT9 plus the four authors, weighted equally (an
assumption written into the file).

**Mallama et al. 2025, arXiv:2507.00107 (V1.5, Guowang).** Both rows come from one summary table, whose text
export shifts the count column by one row; it was realigned by hand, as `transcription.method` records.
Observers, split and period are assumptions. For Guowang the satellites were orbit raising, from about
900 km to 1170 km (mean 1053 km), in an attitude nobody has published.

**Mallama et al. 2023b (BlueWalker 3).** The paper's "regular" magnitudes only: after deployment, outside the
three faint periods when the operator rolled the zenith solar face toward the Sun, and without its
pseudo-specular values. The sampler cannot filter on the roll, but the model flies the nominal attitude
throughout, which is what the subset measures. `n` is derived from the standard deviation and standard error.
The window is measured from the paper's Appendix B visual rows (155 rows replayed with SGP4): Sun −24 to −10 deg
(44% of them below −18 deg: at 516 km the satellite stays lit long after astronomical twilight), elevation
≥ 15 deg. The shell is from the satellite's element sets: 516 km, 53.2°.

**Mallama et al. 2026 (Amazon Leo).** Satellites holding 630 km in the operational attitude, from the paper's
Table 3. Observations by a 50 cm telescope of orbit-raising satellites are excluded.

**Mallama et al. 2026 (Starlink V3).** The first 26 V3 satellites, launched on Starship to 30.5° and observed at
their operational height of 345 km in brightness-mitigation mode; the paper states that SpaceX confirmed both for
every observation. The paper also gives the dimensions the model uses: a 6.4 × 2.7 m chassis and two 20.2 × 6.36 m
arrays, 274 m² in all. Two observers on two nights: McNaught with a video camera at 32° S (99 rows, mornings,
satellites 13 to 58° up) and Harrington visually at 36° N (19 rows, evenings, 8 to 22° up). McNaught's coordinates
are fitted: a least-squares match of the appendix's printed Sun elevations and azimuths against the simulator's
Sun, to 0.03° rms. Harrington's are those of the same observer in the V2 Mini paper. The rows reproduce the
paper's \( n = 118 \), its apparent means (5.44 for all rows, 5.11 for the 69 above 30° of elevation), the
1000-km mean 6.42 and the phase polynomial of its Figure 5 to 0.016 mag. Successive rows of one satellite lie
along a 30.5° circular orbit, which checks times, directions and sites together.

!!! note "Satellites with no dataset"
    The ISS, Tiangong, the commercial stations, the Starship depot, the Reflect Orbital mirror, the SpaceX AI
    satellite, Hubble and debris have no benchmark. Their magnitudes are model predictions with no measurement
    behind them; see [Model provenance](provenance.md) for what each is built from.

## Per-observation replay

A file whose rows carry the observing geometry can be compared one observation at a time:

```bash
python tools/benchmarks/v3_replay.py --benchmark data/benchmarks/mallama2026_starlink_v3.json \
    --model data/satellite_models/starlink_v3.json --tool build/Release/SatModelTool.exe --csv replay.csv
```

For each row the script places the observer at the file's site, puts the satellite on the printed line of sight
at its printed height above the WGS84 ellipsoid, and gives it the velocity of a circular orbit of the shell's
inclination through that point, northbound or southbound, whichever matches the motion to the nearest row of the
same satellite. It then evaluates the model there with `SatModelTool --pass`. The printed magnitudes are
differential against nearby stars, so they are compared with the model's magnitude above the atmosphere.

A replay tests more than a campaign does. `--run-benchmark` draws satellites of the shell at every azimuth and
heading inside the file's Sun and elevation window, which is right when all that is known is the window. When
the observers followed particular passes (one toward the rising Sun and through culmination, another low in
the south-west), the campaign's geometry is not theirs, and its mean differs for that reason alone: for V3 by
0.33 mag. The replay has no such freedom. It is not part of the accuracy gate; the gate runs the file as a
campaign, with the metrics a campaign cannot reproduce listed under `ungated_metrics`.

## Magnitude traces as test files

A magnitude trace exported from the app (format `sat-light-sim-trace/1`, described on
[SatBench and the accuracy gate](satbench.md)) is a second kind of reference file: its header carries every
input of the evaluation, so SatModelTool can re-run it without the app.

- A ground-site mirror's trace lists each ground target as `# ground_target: x y z radius weight`. The fifth
  number is the target's demand weight, which the target choice uses; a file without it is read with weight 1.
- A trace of a ground-site mirror has more rows than the 400 evenly spaced ones: around every turn between
  targets that brings the mirror's reflected Sun near the observer, 39 rows are added within 4° of the closest
  approach, dense across the Sun's 0.53° image. A mirror turning from one site to another can sweep its Sun
  image across an observer in half a second, at magnitude −14; evenly spaced rows 1.8 s apart step over it.
- `SatModelTool --sweep-trace <csv> [--sweep-step 0.01] [--sweep-above -5]` checks that a trace missed nothing.
  It re-evaluates the trace every `--sweep-step` seconds over its span, fails when the trace's peak is more than
  0.3 mag fainter than the sweep's, and lists the intervals brighter than `--sweep-above`.

## Adding a dataset

1. Transcribe the paper into a new `data/benchmarks/<id>.json` following an existing file of the same kind.
   Give every published value a `locator`. Write `null` for anything the paper does not state.
2. Name an existing model in `satellite.model`, or add one ([Satellite models](../modding/satellite-models.md))
   with a full `sources` block.
3. Run `SatModelTool --benchmark <file>`. If the paper lists observations, every check above must pass before
   the file is used for anything.
4. Run `SatModelTool --run-benchmark <file> --samples 5000 --seed 1` and record the result, with its cause if
   it misses, in `data/benchmarks/KNOWN_RESIDUALS.md`.

The accuracy gate picks the new file up automatically: it globs the directory.

## Where in the code

- `src/simulations/SatBenchmark.h/.cpp`: `Benchmark`, `loadBenchmark()`, `benchStats()`, `benchPolyFit()`.
- `tools/sat_model_tool/main.cpp`: `checkBenchmark()`, the `--benchmark` and `--sweep-trace` commands.
- `tools/benchmarks/v3_replay.py`: the per-observation replay.
- `src/simulations/SatTrace.cpp`: the trace file's writer and reader, `refineSatTraceTurns()`.
- `data/benchmarks/*.json`: the datasets.
