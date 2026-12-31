"""Writes data/satellite_models/starcloud3.json: Starcloud's orbital data center satellite ("Starcloud-3", up to 88,000
of them, FCC DA 26-1400, 2026-12-31).

    python tools/make_starcloud_model.py            write the model
    python tools/make_starcloud_model.py --check    fail if the file differs from what this script writes

What is filed, what is said and what is guessed is in the model's "sources". The dimensions that may move when Starcloud
publishes more are the constants below. After a change: tools/make_rocket_models.py --check (does it still fit 50 to a
Starship?).

Body frame: +Z the Sun side (the cells), +Y the span, toward nadir on station, +X trailing.
"""
import json
import os
import sys

OUT = os.path.join(os.path.dirname(__file__), "..", "data", "satellite_models", "starcloud3.json")

TIP = 220.0        # tip to tip (filed: "approximately 6 x 220 m")
CHORD = 6.0        # the footprint's other side
WING = 107.0       # each array's length (filed)
BLANKET = 5.0      # each array's width (filed)
RAD = CHORD - BLANKET  # the radiator strip beside it: what is left of the footprint
BODY = (5.4, 2.7, 0.5)  # the bus slab; the optical terminals fill the last 0.3 m at each end of its 6 m
ROOT = 0.5 * TIP - WING     # the arrays' inner edge (3.0 m; the slab ends at 1.35)
STOW_ROOT = 0.5 * BODY[1] + 0.15
STOW = 0.011       # the packs' share of the span: 1.2 m, half of the slab's back each
HINGE_Z = -0.27    # the packs fold over the slab's back about its edge

S16 = ("Starcloud, response to the Space Bureau's information request of 2026-08-28 (filed 2026-09-16, ICFS "
       "SAT-LOA-20260202-00073)")
CEO = "Philip Johnston (CEO), The Split podcast, 2026-11-20"
CTO = "Ezra Feilden (CTO), Sourcery video, 2026-10-31, as summarised by thespacewiki.com/wiki/starcloud"


def r(v):
    return [round(x, 4) for x in v]


def wing(sign):
    """One wing: blanket + radiator strip in one plane, a lattice mast behind them, end bars. All stowed together."""
    s = "nadir" if sign > 0 else "zenith"
    move = {"stow": {"axis": [0, sign, 0], "root": STOW_ROOT, "scale": STOW, "phase": [0.3, 1.0]},
            "fold": {"point": [0, sign * 0.5 * BODY[1], HINGE_Z], "axis": [1, 0, 0], "angle_deg": -180.0 * sign,
                     "phase": [0.08, 0.3]}}
    yc = sign * (ROOT + 0.5 * WING)
    # The strips lie on OPPOSITE edges of the two wings: sunlight pushes about twice as hard on a mirror as on cells,
    # and two strips on one edge would turn the satellite about its span, the one axis gravity does not hold.
    xr, xb = sign * -0.5 * (CHORD - RAD), sign * 0.5 * (CHORD - BLANKET)
    mast0 = 0.5 * BODY[1]
    mast_l = 0.5 * TIP - mast0
    out = [
        {"name": "array_" + s, "type": "plane", "group": "bus", "size": [BLANKET, WING], "position": r([xb, yc, 0]),
         "material": "solar_cell", "back_material": "array_back"},
        {"name": "radiator_" + s, "type": "plane", "group": "bus", "size": [RAD, WING], "position": r([xr, yc, 0]),
         "material": "osr", "back_material": "osr"},
        {"name": "mast_" + s, "type": "box", "group": "bus", "size": r([0.24, mast_l, 0.2]),
         "position": r([0, sign * (mast0 + 0.5 * mast_l), -0.13]), "material": "mast_truss", "render_only": True},
        {"name": "root_bar_" + s, "type": "box", "group": "bus", "size": [CHORD, 0.12, 0.08],
         "position": r([0, sign * (ROOT - 0.06), -0.045]), "material": "spar_metal", "render_only": True},
        {"name": "tip_bar_" + s, "type": "box", "group": "bus", "size": [CHORD, 0.12, 0.08],
         "position": r([0, sign * (0.5 * TIP - 0.06), -0.045]), "material": "spar_metal", "render_only": True},
    ]
    for c in out:
        c.update(json.loads(json.dumps(move)))
    return out


def terminals():
    out = []
    for ix, sx in (("trail", 1), ("lead", -1)):
        for iy, sy in (("nadir", 1), ("zenith", -1)):
            x, y = sx * (0.5 * BODY[0] + 0.15), sy * 1.1
            rise = {"stow": {"axis": [0, 0, 1], "root": 0.0, "scale": 0.4, "phase": [0.0, 0.08]}}
            n = "laser_terminal_%s_%s" % (ix, iy)
            out.append({"name": n + "_base", "type": "cylinder", "group": "bus", "radius": 0.13, "height": 0.4,
                        "position": r([x, y, 0.1]), "material": "black_paint", "render_only": True, **rise})
            out.append({"name": n + "_head", "type": "sphere", "group": "bus", "radius": 0.14,
                        "position": r([x, y, 0.42]), "material": "terminal_mli", "render_only": True, **rise})
    return out


def thrusters():
    # "Triple redundant propulsion" (application, narrative p. 4): three pods on the trailing edge.
    return [{"name": "thruster_pod_%d" % i, "type": "box", "group": "bus", "size": [0.16, 0.3, 0.3],
             "position": r([0.5 * BODY[0] + 0.08, y, 0]), "material": "black_paint", "render_only": True}
            for i, y in enumerate((-0.45, 0.0, 0.45))]


def model():
    parts = [{"name": "bus", "type": "box", "group": "bus", "size": list(BODY), "material": "bus_metal"}]
    for sign in (1, -1):
        parts += wing(sign)
    parts += terminals() + thrusters()
    detail = [c["name"] for c in parts if c.get("render_only")]
    return {
        "name": "Starcloud-3 orbital data center satellite",
        "note": "GENERATED by tools/make_starcloud_model.py - edit that. Starcloud-3: up to 88,000 satellites in five "
                "dawn-dusk rings, FCC DA 26-1400 (2026-12-31). One rigid flat plate 6 x 220 m, its span to nadir, its "
                "cells to the Sun side of the orbit plane, edge-on to the flight direction. Body frame: +Z the Sun "
                "side, +Y the span (nadir), +X trailing. The Sun side is the ANTI orbit normal for a 06:00 ascending "
                "node (ltan_h 6); a roster entry at 18:00 would show it its back.",
        "deployment": {"unfold_delay_s": 5400, "unfold_s": 1200},
        "materials": [
            {"name": "bus_metal", "preset": "aluminum", "roughness": 0.23, "pattern": "panel_seams"},
            {"name": "array_back", "preset": "solar_array_back"},
            {"name": "osr", "preset": "osr_radiator", "roughness": 0.03},
            {"name": "mast_truss", "preset": "truss", "truss_pitch": 0.6},
            {"name": "spar_metal", "preset": "aluminum", "roughness": 0.3},
            {"name": "terminal_mli", "preset": "mli_foil"},
        ],
        "attitude_groups": [
            {"name": "bus", "primary": {"axis": [0, 1, 0], "target": "nadir"},
             "secondary": {"axis": [0, 0, 1], "target": "anti_orbit_normal"}},
        ],
        "components": parts,
        "sources": [
            {"subject": "attitude", "status": "derived",
             "value": "fixed in the orbit frame: span to nadir, cells square to the orbit plane on its Sun side",
             "source": S16 + " 10d: 'the platform is oriented edge-on to the velocity vector'; its debris logs run with "
                       "'Orientation = Gravity Gradient'. The vertical span is the project owner's choice (2026-12-31); "
                       "it is the attitude gravity holds. No Sun tracking is filed; none is modelled."},
            {"subject": "bus", "status": "estimate", "value": "5.4 x 2.7 x 0.5 m slab, 6.0 m with the terminals",
             "source": CEO + ": 'a flat disc in the middle ... about six meters by six meters square', 'about six "
                       "meters long'. " + CTO + ": up to 50 in a Starship, two to a layer. Two 6 x 6 m bodies do not "
                       "fit side by side in an 8 m bay; two of 6.0 x 2.7 m do (a 6.0 x 5.5 m pair). The thickness is "
                       "an estimate (Starlink V3's)."},
            {"subjects": ["array_nadir", "array_zenith"], "status": "sourced",
             "value": "two 5.0 x 107.0 m flexible blankets (1,070 m2), 535 kg each; 187 W/m2 at 200 kW",
             "source": S16 + " 10d, 10g: gross footprint 'approximately 6 x 220 m'; each array 'approximately 5.0 m by "
                       "107.0 m', silicon cells under coverglass on a polymeric backsheet, Z-folded, tensioned. "
                       "200 kW: " + CEO + "."},
            {"subjects": ["radiator_nadir", "radiator_zenith"], "status": "estimate",
             "value": "a 1.0 x 107 m two-sided strip beside each blanket, in its plane (214 m2), on opposite edges",
             "source": "No radiator size is published. The strip is what the filed 6 m footprint leaves beside the "
                       "filed 5 m blanket. 200 kW needs ~227 m2 at 60 C there (emissivity 0.82, one face sunlit at "
                       "absorptance 0.12, both seeing the Earth), ~195 m2 at 70 C. Against it: the filed area-to-mass "
                       "ratio (0.651 m2/kg at 2,000 kg) is about twice a flat plate's, which could mean radiators "
                       "standing across the arrays. Coplanar chosen by the project owner, 2026-12-31."},
            {"subject": "osr", "status": "estimate", "value": "optical solar reflectors, roughness 0.03",
             "source": "The project owner (2026-12-31): OSR. The preset's 0.01 is a rigid panel's; a 107 m deployed "
                       "strip is taken as flat to a couple of degrees."},
            {"subjects": ["bus_metal", "array_back"], "status": "estimate",
             "value": "aluminium as the other flat satellites; the solar_array_back preset",
             "source": "No published data. Starcloud says brightness mitigation is 'a design requirement' and names "
                       "none (response to comments, 2026-04-26)."},
            {"subjects": detail + ["mast_truss", "spar_metal", "terminal_mli"], "status": "estimate",
             "value": "render-only: masts, end bars, four optical terminals, three thruster pods",
             "source": CEO + ": 'on the corners, it has these optical terminals'. Application narrative (2026-02-04): "
                       "'triple redundant propulsion systems'. They never enter the photometry."},
            {"subjects": ["deployment"], "status": "estimate",
             "value": "1.5 h (+-15%) after release: the terminals rise, the two packs swing off the slab's back, then "
                      "the wings run out over 14 min. Stowed 6.0 x 2.7 x 0.8 m, 50 to a Starship in 25 layers of two",
             "source": S16 + " 4: detumble, then optical terminals, then 'deployment and verification of the solar "
                       "arrays'. No times are filed. 1.5 h lets the train spread: 220 m satellites leave ~75 m apart."},
        ],
    }


def main():
    text = json.dumps(model(), indent=4) + "\n"
    if "--check" in sys.argv:
        same = os.path.exists(OUT) and open(OUT, encoding="utf-8").read() == text
        print("starcloud3.json: " + ("up to date" if same else "DIFFERS from tools/make_starcloud_model.py"))
        sys.exit(0 if same else 1)
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("wrote", os.path.normpath(OUT))


if __name__ == "__main__":
    main()
