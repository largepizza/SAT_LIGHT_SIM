"""Writes the two brightness-mitigated Starmind AI1 variants from data/satellite_models/spacex_ai_sat.json.

    python tools/make_starmind_mitigated.py          # write both files
    python tools/make_starmind_mitigated.py --check  # fail if either file differs from what would be written

SpaceX has published no brightness mitigation for Starmind (its January 2026 narrative promises only
"industry-leading brightness mitigations"). These variants apply Starlink's published measures to the AI1 so the
sim can show what they would buy (photometry.brightness_mitigation; constellations.json "type_mitigated"):

  both orbits   the bus black (Low Reflectivity Black, SpaceX 2022) with the dielectric mirror film as its nadir face,
                and an opaque dark array backsheet (V2 Mini) in place of the white substrate. The film is NADIR_FILM,
                the nadir face AS MEASURED on Starlink V3 (the other Starship-class SpaceX bus): GGX alpha 0.10,
                fitted to Mallama et al. 2026's 118 magnitudes (arXiv:2612.15623; data/benchmarks/
                mallama2026_starlink_v3.json, tools/benchmarks/v3_replay.py). Until 2026-12-11 it was the gen-2 preset
                (Beckmann alpha 0.03, a guess fitted to the V2 Mini's 2023 mean), which reads the V3 1.9 mag too
                faint and the mitigated Starmind 2-3 mag fainter than this: that variant is the best case, not the
                expectation (docs/subsystems/satellites.md, "Starlink V3 calibration")
  attitude      a FLOOR on the Sun-tracking arrays: they track the Sun exactly until the cell face would point
                less than FLOOR_DEG above the satellite's local horizontal, and hold there (the gimbal limit is
                90 - floor; the bus is nadir-locked). The cells then never look down at the
                night side under them, and their back never turns to the Sun. SSO floor 20 deg (92% of tracking's
                orbit-average power), 30 deg shells floor 45 deg (84%).

Why not Starlink's "within 22 deg of flat" (2026-12-07 attitude benchmark, Rubin, equinox + solstice nights, Satellite
Light Statistics): Starlink holds its arrays edge-on to the Earth's limb, which IS ~22 deg at 550 km, but the limb dips
26-30 deg at the Starmind 30 deg shells' 686-978 km. When the Sun is between 22 deg and the limb dip below a satellite's
horizon (it is still lit, and seen from astronomically dark sites) the 22 deg clamp turns the 631 m2 array's back to
the Sun, mag 3-4: more Starminds brighter than mag 6 in full darkness than with no mitigation of the attitude at all,
at 64% of tracking's power. Floor 45 deg: 40x fewer in darkness, 30% fewer in twilight, at 84%. (The joint can also
follow the limb exactly - "limit_ref": "limb" - which fixes the backs at 67.5% power; the floor still does better.)

  bus pitch     the bus pitched BUS_PITCH_DEG about its Y axis, the nadir film tilted away from the Sun's azimuth (the
                bus's +X keeps the Sun's side), with the gimbal limit that much smaller: the arrays' pose and power do
                not change. A nadir mirror sends sunlight to the ground only while the Sun is behind the Earth, but the
                film's lobe (Beckmann alpha 0.03) is wide enough that, with the Sun just above the satellite's limb,
                observers low toward the Sun see its tail: mag -3 (apparent -2) single, -5.6 for a formation of 10
                (issue_20261210_184407). The pitch moves the mirror direction 2 x 4 = 8 deg clear of the limb, more
                than the lobe: the reporter's flash -2.0 -> +6.8 (numbers: docs/subsystems/satellites.md, "Starmind
                attitude benchmark"). The nadir face points 4 deg off nadir all the time (a phased array steers that
                electronically); a pitch of 2 deg leaves formations of 10 at mag -1.6, 3 deg clears them by ~1 mag.
                Those numbers are the gen-2 film's. With the V3-calibrated lobe (GGX alpha 0.10, a power-law tail)
                4 deg no longer clears it: the film is 66-86% of the sightings over the IAU limit, and at Rubin on
                the June solstice night Starminds brighter than mag 0 come back (18 Starmind-hours in darkness, peak
                -0.2; 529 before the pitch, 0 with the gen-2 film). What the pitch buys now is shade: the film is
                sunlit only while the Sun is further below the satellite's horizontal than the pitch, so a pitch of
                the limb dip (23-30 deg at 559-1002 km) takes it out of sunlight altogether. Share of sightings over
                the limit, pitch 4 / 12 / 20 / 30: 77-82% / 54-63% / 32-45% / 26-28% (the gen-2 film: 13-32%).
                BUS_PITCH_DEG is 12 since 2026-12-13 (the user's interim choice; it was 4): the baked pitch, and
                the default of the live setting photometry.starmind_bus_pitch_deg, which turns the root by the
                difference at run time (SatelliteSim::applyStarmindBusPitch; docs/subsystems/satellites.md,
                "Starlink V3 calibration" and "Live bus pitch"). Keep the two in step: a model baked at another
                pitch still flies the setting's value, but SatModelTool's ladders read the files.
  tilt          the cells turned TILT_DEG further from the Sun, on top of the floor ("angle_deg" on the array group's
                flare_mitigation_tilt joint: the design's own tilt, flown with the global flare-mitigation tilt
                setting at 0; the setting only acts above it, up to the joint's "limit_deg"). At 15 deg the cell
                face stops being the brightest surface in most of the sightings it led (22% of the over-limit
                sightings at SSO 575 km with no tilt, 13% at 15), the yearly medians gain 0.03-0.12 mag and nothing
                after, and the power while the Sun is above the floor is cos 15 = 96.6%. 15 is also all the 30 deg
                shells' floor leaves room for (TILT_LIMIT_DEG).
  raising       open book (every joint at rest: the arrays flat with the bus, the low-drag pose of a fresh train) only
                below OPEN_BOOK_BELOW_KM; above it the attitude above, its mitigation included, eased in over 3 h
                ("deployment": "open_book_below_km"). A train parks at 350 km and climbs to 550-1002 km over 14-36 days
                (launches.json, ~190 m/s to 697 km: ~9e-5 m/s2 of thrust). The Sun-tracking arrays' drag (orbit-average
                frontal ~320 m2, Cd 2.2, 3,000 kg, CIRA-72 mean density) is 72% of that thrust at 350 km, 12% at 450,
                5% at 500 (15% at solar maximum), 2% at 550: below ~500 km the open book buys the climb, above it the
                attitude costs almost nothing. (2026-12-10, issue_20261210_183859: flat to the sky the whole climb, a
                raising AI1 was mag 2.7 in full darkness with none of the type's mitigation.)

The base model stays the source of truth for geometry, stowage and deployment: rerun this after editing it.
"""
import copy
import json
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODELS = ROOT / "data" / "satellite_models"
BASE = MODELS / "spacex_ai_sat.json"

SPACEX_2022 = ("SpaceX, 'Brightness Mitigation Best Practices for Satellite Operators' (2022, "
               "api.starlink.com/public-files/BrightnessMitigationBestPracticesSatelliteOperators.pdf)")
MALLAMA_2023 = "Mallama, Cole, Harrington & Maley 2023 (arXiv:2306.06657) section 5"
# Lowest elevation of the cell face above the satellite's local horizontal (see the docstring).
FLOOR_DEG = {"sso": 20.0, "30": 45.0}
# The most the flare-mitigation tilt may add on top of the floor (see build()): 90 - floor - limb dip, the dip of the
# highest shell (SSO 985 km: 30.0 deg; 30 deg shells 962 km: 29.7 deg).
TILT_LIMIT_DEG = {"sso": 40.0, "30": 15.0}
# The tilt the design flies on its own ("angle_deg" on the same joint: the joint turns max(setting, this), capped at the
# limit above). 15 since 2026-12-13 (the user's choice): the 30 deg shells' limit, and where the yearly medians stop
# improving (docs/subsystems/satellites.md, "The mitigated Starminds fly a 15 deg flare-mitigation tilt").
TILT_DEG = 15.0
# Raising: the open book (every joint at rest, the low-drag pose) only below this height (see the docstring).
OPEN_BOOK_BELOW_KM = 500.0
# The bus pitched this far about its Y axis, the nadir film turned away from the Sun's azimuth (see the docstring).
BUS_PITCH_DEG = 12.0
# The nadir film's material preset (see the docstring): the V3-calibrated nadir face.
NADIR_FILM = "dielectric_mirror_v3"

SPECULATIVE = ("SPECULATIVE: SpaceX states no mitigation for Starmind (sdross0/orbital-datacenter-brightness "
               "ASSUMPTIONS.md rev. 5; FCC DA 26-1273 imposes none). ")


def bus_panels(box):
    """One bus half (a 4.99 x 3 x 0.6 m box) as single-sided panels: the gen-2 film IS its nadir face, black paint the
    zenith, the two sides and the outer end. A box under a film 1 cm proud kept a painted nadir face that only part
    occlusion hid (the Satellite Light Statistics pass has none: its grazing glint counted as the satellite), and the two
    halves' inner ends face each other across 2 cm, never seen. The -X half keeps its launch fold on every panel."""
    x = box["position"][0]
    sx, sy, sz = box["size"]
    side = 1.0 if x > 0 else -1.0
    tag = "posx" if x > 0 else "negx"
    def panel(name, size, pos, rot, material):
        c = {"name": "bus_%s_%s" % (name, tag), "type": "plane", "group": "bus", "size": size, "position": pos,
             "single_sided": True, "material": material}
        if rot:
            c["rotation_deg"] = rot
        if "fold" in box:
            c["fold"] = copy.deepcopy(box["fold"])
        return c
    return [
        panel("nadir_film", [sx, sy], [x, 0, sz / 2], None, NADIR_FILM),
        panel("zenith", [sx, sy], [x, 0, -sz / 2], [180, 0, 0], "bus_metal"),
        panel("side_py", [sx, sz], [x, sy / 2, 0], [-90, 0, 0], "bus_metal"),
        panel("side_ny", [sx, sz], [x, -sy / 2, 0], [90, 0, 0], "bus_metal"),
        panel("end", [sz, sy], [x + side * sx / 2, 0, 0], [0, 90 * side, 0], "bus_metal"),
    ]


def variant(base, orbit):
    m = copy.deepcopy(base)
    sso = orbit == "sso"
    m["name"] = "SpaceX Starmind AI1, brightness-mitigated (%s)" % ("sun-synchronous" if sso else "30 deg shells")
    m["note"] = (
        "GENERATED by tools/make_starmind_mitigated.py from spacex_ai_sat.json - do not edit. " + SPECULATIVE +
        "Starlink's measures on the AI1: the bus black with the dielectric mirror film as its nadir face (as measured "
        "on Starlink V3, Mallama et al. 2026), "
        "the array backs an opaque dark backsheet; the arrays track the Sun but never point their cells less than "
        "%.0f deg above the satellite's horizon (they never look down at the night side, and their backs never turn "
        "to the Sun)." % FLOOR_DEG[orbit] +
        " Geometry, stowage and deployment are the base model's. Base note: " + base["note"])

    for mat in m["materials"]:
        if mat["name"] == "bus_metal":
            mat.clear()
            mat.update({"name": "bus_metal", "preset": "black_paint"})
        elif mat["name"] == "array_back":
            mat.clear()
            mat.update({"name": "array_back", "preset": "array_backsheet_dark"})

    # Each bus half becomes panels whose nadir face is the film (bus_panels).
    comps = []
    for c in m["components"]:
        comps += bus_panels(c) if c["name"] in ("bus_posx", "bus_negx") else [c]
    m["components"] = comps

    # The bus pitched BUS_PITCH_DEG about Y (the nadir film tilted away from the Sun's side): its body axis
    # (sin p, 0, cos p) points at nadir, so +Z (the film's normal) leans toward -X, away from the Sun (+X).
    p = math.radians(BUS_PITCH_DEG)
    bus = next(g for g in m["attitude_groups"] if g["name"] == "bus")
    bus["primary"]["axis"] = [round(math.sin(p), 6), 0.0, round(math.cos(p), 6)]
    g = next(g for g in m["attitude_groups"] if g["name"] == "array_track")
    # The bus's zenith leans BUS_PITCH_DEG toward the Sun, so the gimbal's limit is that much smaller for the same floor
    # above the satellite's horizontal (90 - floor from the local zenith): the arrays' pose, and power, are unchanged.
    g["joint"]["limit_deg"] = 90.0 - FLOOR_DEG[orbit] - BUS_PITCH_DEG
    # The global flare-mitigation tilt (Settings > Photometry) turns the cells further from the Sun ON TOP of the floor.
    # While the Sun is below the satellite's horizontal the floor holds the cells at floor + tilt above it, and once
    # floor + tilt + the Sun's depression passes 90 deg the array BACK faces the Sun. The Sun can sit a limb dip below
    # the horizontal with the satellite still lit, so the tilt is clamped to 90 - floor - (the highest shell's dip):
    # unclamped, a tilt of 30 on the 30 deg shells read medians 3.7-3.8, as bright as the design as filed
    # (qa/waves/20261213 c07's tilt ladder).
    ga = next(g for g in m["attitude_groups"] if g["name"] == "array")
    ga["joint"]["limit_deg"] = TILT_LIMIT_DEG[orbit]
    # ... and the design's own tilt, flown with the global setting at 0 (TILT_DEG).
    ga["joint"]["angle_deg"] = min(TILT_DEG, TILT_LIMIT_DEG[orbit])

    # Raising: open book only below OPEN_BOOK_BELOW_KM, the attitude above (see the docstring).
    m["deployment"]["open_book_below_km"] = OPEN_BOOK_BELOW_KM

    src = m["sources"]
    for s in src:
        if "bus_posx" in s.get("subjects", []):  # the bus's geometry entry: now its panels
            s["subjects"] = ["bus"] + [c["name"] for c in comps if c["name"].startswith("bus_") and
                                       c["name"] not in ("bus_nadir_film_posx", "bus_nadir_film_negx")]
        if s.get("subject") == "bus_metal":
            s.update({"status": "estimate", "value": "Low Reflectivity Black paint (black_paint preset) on the bus",
                      "source": SPECULATIVE + SPACEX_2022 + ": 'Low Reflectivity Black' for complex parts."})
        elif s.get("subject") == "array_back":
            s.update({"status": "estimate", "value": "opaque dark-pigmented backsheet (array_backsheet_dark preset)",
                      "source": SPECULATIVE + SPACEX_2022 + ": an opaque pigment for the solar backsheet, so the "
                      "array back does not glow like a lampshade (V2 Mini)."})
        elif s.get("subject") == "array":
            s.update({"status": "estimate",
                      "value": "the wings tilted %.0f deg off the Sun, toward zenith, about the span (the flare-"
                               "mitigation slider acts only above this, up to %.0f deg)" % (
                                   min(TILT_DEG, TILT_LIMIT_DEG[orbit]), TILT_LIMIT_DEG[orbit]),
                      "source": SPECULATIVE + "Chosen by the 2026-12-13 tilt ladder at a bus pitch of 12 deg (docs/"
                      "subsystems/satellites.md): the cell face stops leading the bright sightings by 15-20 deg, the "
                      "yearly medians gain nothing past 15, power cos(tilt) = 96.6%. Geometry: " + s["source"]})
        elif s.get("subject") == "array_track":
            s.update({"status": "estimate",
                      "value": "both wings on one gimbal about the span axis, tracking the Sun but never pointing the "
                               "cells less than %.0f deg above the satellite's horizon (gimbal within %.0f deg of "
                               "the bus's zenith, which the bus pitch tilts %.0f deg toward the Sun)" % (
                                   FLOOR_DEG[orbit], 90.0 - FLOOR_DEG[orbit] - BUS_PITCH_DEG, BUS_PITCH_DEG),
                      "source": SPECULATIVE + "Chosen by the 2026-12-07 attitude benchmark (tools/make_starmind_"
                      "mitigated.py docstring): " + MALLAMA_2023 + " (SpaceX private communication): 'Gen 2 Starlinks "
                      "place the solar arrays edge-on to the Earth's limb' - a 22 deg clamp at 550 km, which at the "
                      "Starmind shells' 686-1002 km turns the array's back to the Sun; the floor keeps tracking past "
                      "the limb instead. " + SPACEX_2022 + ": terminator tracking costs ~25% of power."})
    src.append({
        "subject": "bus",
        "status": "estimate",
        "value": "nadir-pointing bus pitched %.0f deg about its Y axis, the nadir film tilted away from the Sun's "
                 "azimuth" % BUS_PITCH_DEG,
        "source": SPECULATIVE + SPACEX_2022 + ": SpaceX 'will orient the flat satellite nadir surface so that the "
                  "specular peak never intersects Earth'. The pitch keeps the film's mirror direction %.0f deg clear "
                  "of the Earth's limb, beyond its lobe (issue_20261210_184407; tools/make_starmind_mitigated.py "
                  "docstring)." % (2 * BUS_PITCH_DEG),
    })
    src.append({
        "subjects": ["bus_nadir_film_posx", "bus_nadir_film_negx"],
        "status": "estimate",
        "value": "dielectric (Bragg) mirror film as the bus's nadir face (the bus modelled as panels, so no painted "
                 "face hides under it); reflectance: the %s preset" % NADIR_FILM,
        "source": SPECULATIVE + SPACEX_2022 + ": 'SpaceX covers the bottom of its satellites with a second-"
                  "generation dielectric mirror film'. Reflectance: starlink_v3.json's, the nadir face of the other "
                  "Starship-class SpaceX bus, fitted to Mallama, Cole, McNaught & Harrington 2026 (arXiv:2612.15623; "
                  "GGX alpha 0.10). With the gen-2 preset (the V2 Mini's, Beckmann alpha 0.03) this model reads 2-3 "
                  "mag fainter: a best case.",
    })
    return m


def main():
    base = json.loads(BASE.read_text(encoding="utf-8"))
    check = "--check" in sys.argv
    bad = 0
    for orbit, fname in (("sso", "spacex_ai_sat_mitigated_sso.json"), ("30", "spacex_ai_sat_mitigated_30.json")):
        text = json.dumps(variant(base, orbit), indent=4, ensure_ascii=False) + "\n"
        path = MODELS / fname
        if check:
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                print("STALE:", path.relative_to(ROOT), "(run tools/make_starmind_mitigated.py)")
                bad += 1
        else:
            path.write_text(text, encoding="utf-8", newline="\n")
            print("wrote", path.relative_to(ROOT))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
