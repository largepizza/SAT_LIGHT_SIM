"""Bake data/cities.tsv (the HUD's Look up field and nearest-place label) from GeoNames.

Source: GeoNames (https://www.geonames.org), "cities15000" + countryInfo.txt + admin1CodesASCII.txt from
https://download.geonames.org/export/dump/ — licensed CC BY 4.0 (credit in THIRD_PARTY_NOTICES.txt).

Reproduce (download into an empty folder, run this script from elsewhere, with -I):
    curl -sSfLO https://download.geonames.org/export/dump/cities15000.zip
    curl -sSfLO https://download.geonames.org/export/dump/countryInfo.txt
    curl -sSfLO https://download.geonames.org/export/dump/admin1CodesASCII.txt
    python -I tools/make_cities.py <that folder> data/cities.tsv

Kept: populated places of >= MIN_POP people, without sections of a city (PPLX) or historical, abandoned or destroyed
places (PPLH, PPLQ, PPLW). Output (UTF-8, tab separated, '#' lines are comments):
    C  <iso2>  <country name>
    A  <iso2>.<admin1 code>  <admin1 ascii name>
    <name or empty when it equals the ascii name>  <ascii name>  <lat>  <lon>  <population>  <iso2>  <admin1 code>
"""
import os
import sys
import unicodedata
import zipfile

MIN_POP = 20000
DROP_CODES = {"PPLX", "PPLH", "PPLQ", "PPLW"}


def ascii_fold(s):
    # The app's font is ASCII: country names are shown, so fold their accents ("Curacao", "Reunion").
    return unicodedata.normalize("NFKD", s).encode("ascii", "ignore").decode("ascii")


def main(src_dir, out_path):
    countries = {}
    with open(os.path.join(src_dir, "countryInfo.txt"), encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            c = line.rstrip("\n").split("\t")
            if len(c) > 4 and len(c[0]) == 2:
                countries[c[0]] = ascii_fold(c[4].strip())
    admin1 = {}
    with open(os.path.join(src_dir, "admin1CodesASCII.txt"), encoding="utf-8") as f:
        for line in f:
            c = line.rstrip("\n").split("\t")
            if len(c) >= 3:
                admin1[c[0]] = ascii_fold(c[2].strip())

    rows = []
    with zipfile.ZipFile(os.path.join(src_dir, "cities15000.zip")) as z:
        text = z.read("cities15000.txt").decode("utf-8")
    for line in text.splitlines():
        c = line.split("\t")
        if len(c) < 15:
            continue
        name, ascii_name, lat, lon, code, cc, a1 = c[1], c[2], c[4], c[5], c[7], c[8], c[10]
        pop = int(c[14] or 0)
        if pop < MIN_POP or code in DROP_CODES or not ascii_name:
            continue
        clean = lambda s: s.replace("\t", " ").strip()
        rows.append((pop, clean(name), clean(ascii_name), float(lat), float(lon), cc, a1))
    rows.sort(key=lambda r: -r[0])  # biggest first: the loader and the matcher may rely on it

    used_cc = sorted({r[5] for r in rows})
    used_a1 = sorted({f"{r[5]}.{r[6]}" for r in rows if f"{r[5]}.{r[6]}" in admin1})
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Cities for the HUD's Look up field and nearest-place label (tools/make_cities.py).\n")
        f.write("# Source: GeoNames cities15000 (https://www.geonames.org), CC BY 4.0. "
                f"Populated places of >= {MIN_POP} people.\n")
        f.write("# C <iso2> <country> | A <iso2.admin1> <admin1> | <name or ''> <ascii> <lat> <lon> <pop> <iso2> <admin1>\n")
        for cc in used_cc:
            f.write(f"C\t{cc}\t{countries.get(cc, cc)}\n")
        for k in used_a1:
            f.write(f"A\t{k}\t{admin1[k]}\n")
        for pop, name, ascii_name, lat, lon, cc, a1 in rows:
            shown = "" if name == ascii_name else name
            f.write(f"{shown}\t{ascii_name}\t{lat:.4f}\t{lon:.4f}\t{pop}\t{cc}\t{a1}\n")
    print(f"{len(rows)} places, {len(used_cc)} countries, {len(used_a1)} admin1 regions -> {out_path}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: python -I tools/make_cities.py <geonames download dir> <out.tsv>")
    main(sys.argv[1], sys.argv[2])
