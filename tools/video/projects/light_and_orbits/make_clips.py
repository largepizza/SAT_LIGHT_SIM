#!/usr/bin/env python3
"""Writes the recording script: every engine clip of the video, in one app session.

    python make_clips.py <data dir> <out.satcmd>

Reads ring_spots.json (read_probe.py): the ground points where each mirror ring's reflection lands under a dark
sky. The script records straight to videos/<name>.mp4 (`path play video=`, `video start`), so run it with
`--window 1920x1080 --fixed-dt 0.0333333` (one app frame = one video frame at 30 fps).

Clips, by scene of SCRIPT.md:
  c01_sky      the real roster from the ground in twilight, 20x
  c04_flat     the flat-mirror ring from its reflection point, real time, the flash at 5 s
  c06_45       the 45-degree ring from directly below, looking at the zenith
  c07_two      the two-mirror ring from the ahead mirror's point
  c08_matte    a matte sphere, the camera turning from its sunlit side to its dark side
  c09_polished a polished sphere, the same turn
  c10_plate    the white plate edge-on to the Sun, from above it to below it
  c12_10m      the 10M benchmark set from the ground in twilight, 5x
  c17_year     the terminator and the two sun-synchronous bands from 30,000 km, one frame a day through 2036
  c19_march, c19_june   the same view held on 1 March and 20 June
  c22_march, c22_june   the bands from one ground site at the same twilight, 20x
  c23_real     the real roster's sun-synchronous shells with their orbit lines, two days a frame through 2036
"""
import json
import math
import os
import sys

DATE = "2036-04-15"
FLASH = f"{DATE}T03:00:00Z"
BEFORE = f"{DATE}T02:59:55Z"
AFTER = f"{DATE}T03:00:05Z"
YEAR_VIEW = ["observer lat=0 lon=90 alt=30000000", "camera az=0 el=-90 fov=26"]


def obs(p):
    return f"observer lat={p['lat']:.6f} lon={p['lon']:.6f} agl=2"


def flash_clip(name, pick, aim, fov):
    """Real time through the flash: the camera fixed on where the satellite is at the flash."""
    return [f"time set {FLASH}", obs(pick), "wait 4", f"select sat {pick['sat']}", "wait 3", *aim, f"camera fov={fov}",
            "select none", "wait 20", "path clear", f"path key 0 sim={BEFORE}", f"path key 10 sim={AFTER}",
            f"path play fps=30 video={name}"]


def turn_clip(name, const, frames=180, dist=30):
    """The camera turns about a satellite at the terminator, from the Sun's side to the far side."""
    L = ["time set 2036-03-02T12:00:00Z", "observer lat=0 lon=90 agl=2", "wait 4", f'select const "{const}"', "wait 3",
         f"follow toward=sun dist={dist} side=0", "wait 30", f"video start {name} fps=30"]
    for i in range(frames):
        t = i / (frames - 1)
        side = 172.0 * (3 * t * t - 2 * t * t * t)  # eased
        L += [f"follow toward=sun dist={dist} side={side:.2f}", "wait 1"]
    L += ["video stop", "follow off", "select none"]
    return L


def plate_clip(name, frames=210):
    """From above the plate (its dark top over the lit Earth) round to below it (the Earth-lit underside)."""
    L = ["time set 2036-03-02T12:00:00Z", "observer lat=0 lon=90 agl=2", "wait 4",
         'select const "Demo: white radiator ring"', "wait 3", "follow offset=-30,0,20", "follow aim=sat", "wait 30",
         f"video start {name} fps=30"]
    for i in range(frames):
        t = i / (frames - 1)
        a = math.pi * (3 * t * t - 2 * t * t * t)
        L += [f"follow offset=-30,{14 * math.sin(a):.2f},{20 * math.cos(a):.2f}", "follow aim=sat", "wait 1"]
    L += ["wait 20", "video stop", "follow off", "select none"]
    return L


def main():
    data, out = sys.argv[1], sys.argv[2]
    sp = json.load(open(os.path.join(data, "ring_spots.json")))[DATE]
    fm, m45, tl = sp["flat_mirror"]["pick"], sp["mirror_45"]["pick"], sp["two_lobe"]["pick"]
    L = ["roster set demo", "time pause", "set clouds_v2.coverage 0", "ui hide", "orbits width 2.5", "wait 10"]

    L += flash_clip("c04_flat", fm, ["camera look sel"], 50)
    L += flash_clip("c06_45", m45, ["camera az=0 el=90"], 60)
    L += flash_clip("c07_two", tl, ["camera look sel"], 70)
    L += turn_clip("c08_matte", "Demo: matte spheres")
    L += turn_clip("c09_polished", "Demo: mirror spheres")
    L += plate_clip("c10_plate")

    # The year from 30,000 km over the dusk terminator: one frame a day at noon UTC, so the Earth, the Sun's hour and
    # the sun-synchronous bands hold still and only the terminator's tilt moves.
    L += ["orbits terminator on", *YEAR_VIEW, "time set 2036-01-01T12:00:00Z", "wait 30", "path clear",
          "path key 0 sim=2036-01-01T12:00:00Z", "path key 12.2 sim=2037-01-01T12:00:00Z", "path play fps=30 video=c17_year"]
    for name, day in (("c19_march", "2036-03-01"), ("c19_june", "2036-06-20")):
        L += [f"time set {day}T12:00:00Z", *YEAR_VIEW, "wait 30", "path clear", f"path key 0 fov=26 sim={day}T12:00:00Z",
              f"path key 4 fov=24 sim={day}T12:00:00Z", f"path play fps=30 video={name}"]

    # The bands from the ground at the same twilight in March and June.
    L += ["observer lat=45 lon=0 agl=2"]
    for name, day in (("c22_march", "2036-03-02"), ("c22_june", "2036-06-20")):
        L += [f"time set {day}T18:00:00Z", "time sun -8 setting", "camera az=270 el=45 fov=100", "wait 30", "path clear",
              "path key 0 simadd=0", "path key 6 simadd=120", f"path play fps=30 video={name}"]

    # Ten million satellites from the ground.
    L += ["orbits terminator off", "roster set bench_10m", "wait 30", "observer lat=35 lon=-106 agl=2",
          "time set 2036-06-21T03:00:00Z", "time sun -14 setting", "camera az=300 el=40 fov=90", "wait 60", "path clear",
          "path key 0 simadd=0", "path key 8 az=308 simadd=40", "path play fps=30 video=c12_10m", "perf frames=60 name=bench10m"]

    # The real roster.
    L += ["roster set main", "wait 30", "camera az=300 el=40 fov=90", "wait 60", "path clear", "path key 0 simadd=0",
          "path key 8 az=312 simadd=160", "path play fps=30 video=c01_sky",
          'orbits "SpaceX Starmind - sun-synchronous X-ring" on', "orbits terminator on", *YEAR_VIEW,
          "time set 2036-01-01T12:00:00Z", "wait 40", "path clear", "path key 0 sim=2036-01-01T12:00:00Z",
          "path key 6.1 sim=2037-01-01T12:00:00Z", "path play fps=30 video=c23_real"]

    open(out, "w", encoding="utf-8", newline="\n").write("\n".join(L) + "\n")
    print(f"{len(L)} commands -> {out}")


if __name__ == "__main__":
    main()
