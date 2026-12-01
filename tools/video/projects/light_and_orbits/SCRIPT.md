# Light and orbits: script

Status: approved 2026-11-30. The on-screen lines are as approved; the "what is shown" column is as built.

One video, about four minutes, in two halves that can also be cut as two clips. Each scene has one line of
on-screen text and nothing under it. Styling follows the app's Midnight theme: black background, translucent
black panels, white text, white icons, the HUD's red only for the thing being pointed at.

"Sim" scenes are recorded in the app from the Demonstrators roster set. "Drawn" scenes are Manim, built from
numbers the app exports (lobe dumps, magnitude traces, the off-terminator angle).

## First half: where a satellite's brightness comes from

| # | Source | What is shown | On-screen line |
|---|---|---|---|
| 1 | Sim | A night sky full of satellites, from the ground | Every point here is a shape lit by the Sun and the Earth |
| 2 | Drawn | One flat mirror, the Sun's ray in, the reflected ray out | A flat mirror sends sunlight one way |
| 3 | Drawn | The reflected ray widens into a narrow cone | The beam is as wide as the Sun's disc: half a degree |
| 4 | Sim | The flat-mirror ring passing overhead; one flash | Stand in the beam and it outshines the full Moon |
| 5 | Drawn | Side view of the orbit: tilt the mirror, the beam swings across the ground | Tilt the mirror and the beam moves |
| 6 | Sim | Looking straight up from under the 45-degree ring: the flash comes at the zenith | At 45 degrees it lands straight below |
| 7 | Drawn, then sim | Two mirrors on one bus; the brightness along its ground line, read from the app, peaking at the two predicted points; then the ring seen from one of them | Two mirrors give two flashes, where the geometry says |
| 8 | Drawn, then sim | A matte sphere through its phases; sim points on the textbook curve | A matte sphere follows the textbook phase curve |
| 9 | Drawn, then sim | A polished sphere at the same phases; a flat line | A polished sphere is equally bright from every side |
| 10 | Drawn, then sim | A white plate edge-on to the Sun, the lit Earth below it | Edge-on to the Sun, this plate is lit only by the Earth |
| 11 | Drawn | A OneWeb model: 276 facets merge into 42 lobes (the Starlink models have about ten) | A real satellite is a few dozen of these |
| 12 | Sim | The 10 million satellite benchmark set from the ground in twilight (522,694 above the horizon) | The same sum runs for ten million satellites every frame |
| 13 | Drawn | Model against published magnitudes, per satellite type | Checked against published observations |

## Second half: what a sun-synchronous orbit does over a year

| # | Source | What is shown | On-screen line |
|---|---|---|---|
| 14 | Drawn | Earth with its bulge; an orbit plane turning slowly about the pole | Earth's bulge turns the orbit once a year |
| 15 | Drawn | Top view: the plane keeps the same angle to the Sun all year | So it keeps its hour: here, dawn and dusk |
| 16 | Drawn | Side view: the orbit tilted 7.6 degrees from the pole, the Sun moving 23.4 degrees north and south | It keeps the hour, not the season |
| 17 | Sim | From 30,000 km over the dusk terminator: the terminator and the two bands' orbit lines, one frame a day through 2036 (12 seconds) | Two bands, one terminator, one year |
| 18 | Drawn | The off-terminator angle of both bands through 2036 | Each band swings 31 degrees off the terminator |
| 19 | Sim | The dusk band in March, then in June | March: on the terminator. June: 31 degrees off |
| 20 | Drawn | Earth's shadow; the band dipping into it past 23 degrees | Past 23 degrees it crosses Earth's shadow |
| 21 | Drawn | A calendar strip with both bands' eclipse seasons | Dusk band: May to August. Dawn band: November to February |
| 22 | Sim | The matte-sphere bands from one ground site in March and in June | From the ground the same band changes with the month |
| 23 | Sim | The real filed shells with their orbit lines on | The filed shells do the same |

## Numbers used

All from the sim's own model (J2 inclination, mean-Sun node), for the 565 km band in 2036. They will be re-read
from the app when the scenes are built, and the lines above change if the app disagrees.

- Inclination 97.64 degrees, so the plane is tilted 7.6 degrees from the pole.
- Dusk band (18:00 node): nearest the terminator on March 2 and October 11, farthest on June 21 at 31.1 degrees.
- Dawn band (06:00 node): nearest on April 9 and September 3, farthest on December 22 at 31.1 degrees.
- Eclipses begin 23.3 degrees off the terminator: dusk band May 3 to August 9, dawn band November 4 to February 7.

Read in the app on 2036-03-02 at 03:00 UTC, standing where the geometry says each reflection lands:

- Flat mirror: magnitude -12.7 at the predicted point, -2.0 thirty kilometres away.
- Two-mirror satellite: -11.7 at each mirror's own point, +3.8 between them.
- 45-degree mirror: -13.0 directly below it.
- White plate: no direct sunlight, magnitude 3.4 from earthlight.
- Matte sphere: within 0.03 mag of the textbook curve out to 160 degrees of phase.
- Polished sphere: within 0.09 mag of constant out to 120 degrees.

Flash clips (scenes 4, 6, 7) are shot on 2036-04-15 at 03:00 UTC from ground points where the Sun is 9 degrees below
the horizon: magnitude -13.1 (flat mirror), -13.1 (45-degree mirror), -12.1 (two-mirror satellite).

## Choices made

- Scene 12 carries no frame time on screen. Measured while recording it: GPU 15.4 ms a frame at 1920x1072, clouds off.
- Scene 23 names no operator on screen.
- Music: the app's `leo_motif` track.
