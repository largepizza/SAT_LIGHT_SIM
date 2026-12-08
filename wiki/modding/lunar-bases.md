# Lunar bases

`lunar_bases.json` defines lunar south-pole bases carrying sun-tracking vertical solar arrays whose specular
glints are visible from Earth on the drawn Moon and listed in the Sky events window. Every geometry, material and
schedule figure in the shipped file is a scenario assumption for the late-2030s space-expansion setting.

The file sits next to the executable (`data/lunar_bases.json` in the source tree) and is read once at start-up.
See [Sun, Moon and planets](../simulation/sun-moon-planets.md) for the lunar rotation frame and
[Sky events](../using/sky-events.md) for watching predicted glints.

## Format

```json
{
  "bases": [
    {
      "name": "ILRS (China)",
      "short": "ILRS",
      "lat_deg": -88.8,
      "lon_deg": 123.4,
      "elev_m": 1600,
      "horizon_dip_deg": 1.5,
      "tint": [1.0, 0.97, 0.92],
      "array": {
        "area_km2": 1.0,
        "rows": 500,
        "row_tilt_sigma_deg": 0.8,
        "row_azimuth_sigma_deg": 0.3,
        "panel_flatness_deg": 0.05,
        "lean_deg": 0.0,
        "glass_f0": 0.04,
        "online": "2032-01-01",
        "complete": "2035-06-01"
      }
    }
  ]
}
```

Top-level keys other than `bases` (such as `_comment` and `sources`) are ignored.

| Base field | Type | Default | Meaning |
|---|---|---|---|
| `name` | string | `"Moon base"` | Full display name in the selection panel |
| `short` | string | `name` | Short label used in event lists and harness output |
| `lat_deg` | degrees | required | Selenographic latitude (mean Earth / polar axis, south negative) |
| `lon_deg` | degrees | required | Selenographic east longitude |
| `elev_m` | metres | `1800` | Elevation above the 1737.4 km lunar datum |
| `horizon_dip_deg` | degrees | `1.0` | How far below horizontal the local horizon lies (an elevated crater rim) |
| `tint` | `[r, g, b]` | `[1.0, 0.97, 0.92]` | Colour of the glint sprite |
| `array` | object | required | Solar-array parameters and build schedule (below) |

### Array fields

| Field | Type | Default | Meaning |
|---|---|---|---|
| `area_km2` | km² | `0.1` | Total active panel area at full build-out |
| `rows` | integer ≥ 1 | `400` | Number of vertical-axis tracker rows at full build-out |
| `row_tilt_sigma_deg` | degrees | `0.6` | Per-row hashed Gaussian tilt error |
| `row_azimuth_sigma_deg` | degrees | `0.25` | Per-row hashed Gaussian azimuth tracking error |
| `panel_flatness_deg` | degrees | `0.05` | Within-row panel slope error (blurs the mirrored solar disc) |
| `lean_deg` | degrees | `0.0` | Intentional lean back from vertical (raises the reflected beam) |
| `glass_f0` | 0 to 1 | `0.04` | Cover-glass normal-incidence reflectance (Schlick Fresnel) |
| `online` | UTC date string | required | When construction begins (`YYYY-MM-DD` or `YYYY-MM-DDTHH:MM` UTC) |
| `complete` | UTC date string | required | When the full `area_km2` and `rows` are standing |

Rows come online linearly between `online` and `complete`, so a base produces no glint before `online`. Any
missing required key or malformed date logs an error and disables lunar bases for the run.

## Glint physics and appearance

Near the lunar south pole the Sun stays within about 1.5° of the horizon, so the arrays are modelled as vertical
panels on vertical-axis trackers that follow the Sun's azimuth. A vertical panel facing the Sun mirrors it back
toward the Sun's azimuth at elevation \( 2\,\text{lean} - e_\odot \), so the reflected beam reaches Earth only when
Earth stands near the Sun's azimuth in the base's sky (the Moon within a few degrees of full) and near the
matching elevation (the two eclipse seasons each year when the Moon crosses a node).

The glint irradiance at an observer is the sum over standing rows of a flat mirror's flux:

\[
\frac{I_{\text{obs}}}{I_\odot} = \sum_{\text{rows}} R(i)\, A_{\text{row}} \cos(i)\, \frac{p(\Delta)}{D^2}
\]

where \( R(i) \) is Schlick Fresnel reflectance for cover glass `glass_f0`, \( p(\Delta) \) is the mirrored
solar disc blurred by `panel_flatness_deg`, and \( D \) is the distance from the base to the observer. Sunlight
at the base is clipped against the local horizon (`horizon_dip_deg`) and occulted by the Earth during lunar
eclipses. A single flat panel aimed at the observer reproduces the hand formula
\( m = -26.74 - 2.5 \log_{10}(R A \cos i / (\Omega_\odot D^2)) \) to \( 10^{-6} \) mag.

On screen, a visible glint is drawn as a point source at the base's selenographic position on the drawn Moon disc
(clamped 2% inside the edge when an elevated rim sees Earth slightly past the smooth limb), refracted and
extinguished by the atmosphere with the point, bloom and glare response of a city light. Clicking the glint selects
the base and displays its live magnitude, lit row count and next glint window.

## Shipped bases

`data/lunar_bases.json` ships two south-pole bases:

| Base | Location | Array | Schedule | Typical peak (above air) |
|---|---|---|---|---|
| **ILRS (China)** | Shackleton SE ridge (`88.8° S, 123.4° E`, `1600 m`) | 1.0 km², 500 rows, tilt σ 0.8°, az σ 0.3° | January 2032 to June 2035 | mag −1.2 to −2.4 |
| **Artemis Base Camp (NASA)** | Shackleton–de Gerlache connecting ridge (`89.684° S, 196.739° E`, `1900 m`) | 0.1 km², 100 rows, tilt σ 0.6°, az σ 0.25° | June 2032 to December 2033 | mag 0 to +1.9 |

Over a two-year span from November 2036, ILRS produces 12 windows brighter than mag 3 (2–11 h each, phase angle
0.4–5°) and Artemis produces 7, peaking in January–March and May–July.

## Settings and tools

| Setting | `settings.json` key | Default |
|---|---|---|
| Moon base glints | `moon_bases.enabled` | `true` |
| Tilt jitter scale | `moon_bases.tilt_jitter_scale` | `1.0` |
| Sky event mag limit | `moon_bases.event_mag_limit` | `3.0` |

- **Harness:** `moonbase [state] | windows [days=] [limit=] [jitter=] | check` inspects live base geometry,
  searches upcoming glint windows, and runs the single-panel hand-formula check.
- **Offline CLI:**

```bash
cmake --build build --config Release --target LunarGlintTool
build/Release/LunarGlintTool data/lunar_bases.json --days 730 --limit 6
```

## Where in the code

- `src/simulations/LunarBases.h`, `src/simulations/LunarBases.cpp`: `loadBases()`, `moonBodyFrame()`,
  `geometryAt()`, `glintRows()`, `glintAggregate()`, `bestSite()`, `findWindows()`.
- `src/simulations/SatelliteSimMoonBases.cpp`: `moonBasesLoad()`, `moonBasesFill()`, `pickMoonBaseAt()`,
  `harnessMoonBase()`.
- `src/simulations/SatelliteSimSkyEvents.cpp`: `MOON BASE GLINT` event generation.
- `tools/lunar_glint_tool/main.cpp`: `LunarGlintTool`.
