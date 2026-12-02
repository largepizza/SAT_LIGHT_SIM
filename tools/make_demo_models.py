#!/usr/bin/env python3
"""Writes the demonstrator satellite models (data/satellite_models/demo_*.json).

Bare-bones shapes that each show one term of the lighting model, flown by the "demo" roster set
(data/constellation_sets/demo.json):

  demo_mirror         one flat mirror, dark back: a single specular lobe.
  demo_mirror_down    the same mirror held at normalize(sun + nadir): its reflection goes straight down.
  demo_radiator       a matte white plate, edge-on to the Sun and facing the Earth: lit by earthshine alone.
  demo_two_lobe       two mirrors whose reflections leave 15 deg ahead of and 15 deg behind the first model's
                      (two ground points ~350 km apart along the track).
  demo_sphere_matte   a Lambert sphere (closed-form phase curve).
  demo_sphere_mirror  a mirror sphere (the same brightness at every phase angle).
  demo_box_wings      a box with two Sun-tracking wings: six face lobes plus the wings' two (the lobe explorer's
                      teaching case).

Sun-referenced body frame (the first, third and fourth): +Z = nadir exactly, +X = as near the Sun as that
allows. On a dawn-dusk sun-synchronous orbit the Sun is near the horizontal, psi = 90 deg from nadir. A mirror
whose normal is t from nadir toward the Sun reflects along (2t - psi) from nadir, measured toward the Sun:
t = 45 deg is straight down, t = 35 deg lands 20 deg past nadir on the night side (about 200 km from the ground
track from 560 km). The dark bus and struts are render_only: the 3D view shows a satellite, the photometry sees
the plates alone.

Run from the repo root:  python tools/make_demo_models.py
"""
import json
import math
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "satellite_models")

MIRROR_TILT_DEG = 35.0   # the mirror normal, from nadir toward the Sun
OFF_NADIR_DEG = 2.0 * MIRROR_TILT_DEG - 90.0   # -20: where its reflection goes (negative = night side)
TWO_LOBE_ALONG_DEG = 15.0  # the two-lobe model's reflections, ahead of / behind that direction
PLATE_M = 10.0
SPHERE_R_M = 5.0
POLISH_ROUGHNESS = 0.1

MATERIALS = [
    {"name": "demo_mirror", "preset": "mirror"},
    {"name": "demo_dark", "preset": "black_paint", "diffuse_albedo": 0.02, "specular_f0": 0.0, "roughness": 0.5},
    {"name": "demo_white", "preset": "white_paint", "diffuse_albedo": 0.8, "specular_f0": 0.0, "roughness": 0.5},
    {"name": "demo_bus", "preset": "black_paint"},
    # The sphere's metal: polished, not a perfect mirror. A faceted sphere needs each facet's lobe as wide as the
    # facets are apart (5.7 deg at 3 subdivisions), or it glints facet by facet.
    {"name": "demo_polished", "preset": "mirror", "roughness": POLISH_ROUGHNESS},
    # The box with wings (the lobe explorer's teaching case): a pale, satin box, shiny dark cells, a matte back.
    {"name": "demo_box", "preset": "white_paint", "diffuse_albedo": 0.45, "specular_f0": 0.04, "roughness": 0.35},
    {"name": "demo_cells", "preset": "solar_cell"},
    {"name": "demo_back", "preset": "white_paint", "diffuse_albedo": 0.3, "specular_f0": 0.04, "roughness": 0.4},
]

BOX_M = [3.0, 2.0, 1.0]       # the box with wings: x (velocity), y (cross-track), z (nadir)
WING_M = [3.0, 5.0]           # each wing: x by y
WING_GAP_M = 0.3              # between the box's side and a wing's root

SUN_FRAME = [{
    "name": "bus",
    "primary": {"axis": [0, 0, 1], "target": "nadir"},
    "secondary": {"axis": [1, 0, 0], "target": "sun"},
}]
ORBIT_FRAME = [{
    "name": "bus",
    "primary": {"axis": [0, 0, 1], "target": "nadir"},
    "secondary": {"axis": [1, 0, 0], "target": "velocity"},
}]


def norm(v):
    n = math.sqrt(sum(c * c for c in v))
    return [c / n for c in v]


def quat_z_to(n):
    """The rotation taking +Z onto unit vector n, as [w, x, y, z]."""
    n = norm(n)
    c = max(-1.0, min(1.0, n[2]))
    axis = [-n[1], n[0], 0.0]  # z x n
    s = math.sqrt(axis[0] ** 2 + axis[1] ** 2)
    if s < 1e-12:
        return [1.0, 0.0, 0.0, 0.0] if c > 0 else [0.0, 1.0, 0.0, 0.0]
    half = 0.5 * math.acos(c)
    k = math.sin(half) / s
    return [round(q, 9) for q in (math.cos(half), axis[0] * k, axis[1] * k, 0.0)]


def mirror_normal_for(reflect_dir, sun=(1.0, 0.0, 0.0)):
    """The mirror normal that sends light from `sun` out along `reflect_dir`."""
    r = norm(reflect_dir)
    return norm([r[i] + sun[i] for i in range(3)])


def bus_parts(back_of):
    """A small dark bus behind a plate at the origin, drawn only (never in the photometry)."""
    n = norm(back_of)
    pos = [round(-1.2 * c, 6) for c in n]
    return [{
        "name": "bus_box", "type": "box", "group": "bus", "size": [1.6, 1.6, 1.2], "position": pos,
        "rotation_quat": quat_z_to(n), "material": "demo_bus", "render_only": True,
    }]


def plate(name, normal, material, back, size=PLATE_M, position=(0.0, 0.0, 0.0)):
    return {
        "name": name, "type": "plane", "group": "bus", "size": [size, size], "position": list(position),
        "rotation_quat": quat_z_to(normal), "material": material, "back_material": back,
    }


def model(name, note, groups, components):
    used = set()
    for c in components:
        used.add(c["material"])
        if "back_material" in c:
            used.add(c["back_material"])
    return {
        "name": name,
        "note": "Generated by tools/make_demo_models.py. " + note,
        "materials": [m for m in MATERIALS if m["name"] in used],
        "attitude_groups": groups,
        "components": components,
        "sources": [{"subject": "everything", "status": "estimate", "value": "a demonstrator, not a real satellite",
                     "source": "tools/make_demo_models.py"}],
    }


def main():
    t = math.radians(MIRROR_TILT_DEG)
    n_mirror = [math.sin(t), 0.0, math.cos(t)]
    off = math.radians(OFF_NADIR_DEG)
    models = {}

    models["demo_mirror"] = model(
        "Demo: flat mirror",
        f"One {PLATE_M:g} m flat mirror with a dark back, fixed to a nadir-pointing bus: a single specular lobe. "
        f"Body +Z = nadir, +X toward the Sun; the mirror normal is {MIRROR_TILT_DEG:g} deg from nadir toward the Sun, "
        f"so with the Sun on the horizontal its reflection leaves {abs(OFF_NADIR_DEG):g} deg past nadir on the night side.",
        SUN_FRAME, [plate("mirror", n_mirror, "demo_mirror", "demo_dark")] + bus_parts(n_mirror))

    models["demo_mirror_down"] = model(
        "Demo: 45 degree mirror",
        f"One {PLATE_M:g} m flat mirror with a dark back, held at normalize(sun + nadir) (sun_reflect_nadir): "
        "its reflection of the Sun goes straight down at every point of the orbit. Body +Z = the mirror normal.",
        [{"name": "bus",
          "primary": {"axis": [0, 0, 1], "target": "sun_reflect_nadir"},
          "secondary": {"axis": [1, 0, 0], "target": "velocity"}}],
        [plate("mirror", [0, 0, 1], "demo_mirror", "demo_dark")] + bus_parts([0, 0, 1]))

    models["demo_radiator"] = model(
        "Demo: white radiator plate",
        f"One {PLATE_M:g} m matte white plate (Lambert, no specular), exactly edge-on to the Sun and turned as "
        "far toward the Earth as that allows: no direct sunlight ever reaches it, so what an observer sees is "
        "earthshine. Body +X = the Sun exactly, +Z = as near nadir as that allows; the plate normal is +Z.",
        [{"name": "bus",
          "primary": {"axis": [1, 0, 0], "target": "sun"},
          "secondary": {"axis": [0, 0, 1], "target": "nadir"}}],
        [plate("plate", [0, 0, 1], "demo_white", "demo_white")])

    lobes = []
    for sign, tag in ((1.0, "ahead"), (-1.0, "behind")):
        r = [math.sin(off), sign * math.tan(math.radians(TWO_LOBE_ALONG_DEG)) * math.cos(off), math.cos(off)]
        lobes.append((tag, mirror_normal_for(r), sign))
    comps = [plate("mirror_" + tag, n, "demo_mirror", "demo_dark", size=8.0, position=(0.0, 5.5 * sign, 0.0))
             for tag, n, sign in lobes]
    models["demo_two_lobe"] = model(
        "Demo: two-lobe mirror",
        "Two 8 m flat mirrors with dark backs on a nadir-pointing bus (+Z = nadir, +X toward the Sun, +Y along the "
        f"track). Their reflections leave {abs(OFF_NADIR_DEG):g} deg past nadir on the night side, one "
        f"{TWO_LOBE_ALONG_DEG:g} deg toward +Y and one {TWO_LOBE_ALONG_DEG:g} deg toward -Y: two ground points about "
        "350 km apart along the track from 680 km. One satellite does not give one observer both flashes (the "
        "Earth turns ~22 km in the 48 s between them, the beam is 5 km wide); a ring of them flashes at two "
        "fixed places in that observer's sky.",
        SUN_FRAME, comps + bus_parts([0.5, 0.0, 0.85]))

    models["demo_sphere_matte"] = model(
        "Demo: matte sphere",
        f"A {SPHERE_R_M:g} m radius Lambert sphere (albedo 0.8, no specular). Closed form: intensity = "
        "(2 / (3 pi)) albedo r^2 E (sin(phi) + (pi - phi) cos(phi)) at phase angle phi.",
        ORBIT_FRAME, [{"name": "sphere", "type": "sphere", "group": "bus", "radius": SPHERE_R_M, "subdivisions": 3,
                      "material": "demo_white"}])

    models["demo_sphere_mirror"] = model(
        "Demo: mirror sphere",
        f"A {SPHERE_R_M:g} m radius mirror sphere. Closed form: intensity = F r^2 E / 4 at every phase angle "
        "(F = the mirror's reflectance).",
        ORBIT_FRAME, [{"name": "sphere", "type": "sphere", "group": "bus", "radius": SPHERE_R_M, "subdivisions": 3,
                      "material": "demo_polished"}])

    wing_y = BOX_M[1] / 2 + WING_GAP_M + WING_M[1] / 2
    wings = [{"name": "wing_" + tag, "type": "plane", "group": "wings", "size": WING_M,
              "position": [0.0, sign * wing_y, 0.0], "rotation_deg": [180, 0, 0],
              "material": "demo_cells", "back_material": "demo_back"} for tag, sign in (("left", 1.0), ("right", -1.0))]
    models["demo_box_wings"] = model(
        "Demo: box with wings",
        f"A {BOX_M[0]:g} x {BOX_M[1]:g} x {BOX_M[2]:g} m box (six faces, six lobes) with two {WING_M[0]:g} x "
        f"{WING_M[1]:g} m wings on one cross-track hinge that turn their cells to the Sun (two lobes: every cell "
        "faces the same way, and so does every back). Body +Z = nadir, +X = velocity, +Y = cross-track. The lobe "
        "explorer's teaching case: six face regions, three of them lit, and the wings' lobe sliding over them as the "
        "hinge turns.",
        ORBIT_FRAME + [{"name": "wings", "parent": "bus",
                        "hinge": {"position": [0, 0, 0], "axis": [0, 1, 0]},
                        "joint": {"mode": "track", "vector": [0, 0, -1], "target": "sun"}}],
        [{"name": "box", "type": "box", "group": "bus", "size": BOX_M, "material": "demo_box"}] + wings)

    os.makedirs(OUT, exist_ok=True)
    for mid, m in models.items():
        path = os.path.join(OUT, mid + ".json")
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(m, f, indent=2)
            f.write("\n")
        print("wrote", os.path.relpath(path))
    for tag, n, _ in lobes:
        print(f"two-lobe {tag}: normal = ({n[0]:.4f}, {n[1]:.4f}, {n[2]:.4f})")


if __name__ == "__main__":
    main()
