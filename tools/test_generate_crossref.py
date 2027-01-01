"""Exercise bright Gaia imports and catalog row links through the generator."""

import csv
from pathlib import Path
import subprocess
import sys
import tempfile
import re


REPO = Path(__file__).resolve().parent.parent
SOURCE = 5979926504430920000
HEADER = ("source_id", "ra", "dec", "phot_g_mean_mag", "teff_gspphot",
          "primary_source_id", "component")


def baked_row(source, identifier, name, visual=8.1, color_index="  0.65", hip=0):
    row = [" "] * 655
    for offset, value in (
        (0, identifier), (15, name), (55, "17 11 17.0 -32 19 30"),
        (76, f"{visual:6.2f}"), (83, "G2 V"), (99, color_index),
        (120, str(hip).rjust(6) if hip else ""), (468, "SC2"), (513, str(source).rjust(20)),
    ):
        row[offset:offset + len(value)] = value
    return "".join(row) + "\n"


def generate(binary, directory, rows):
    data = directory / "bright.tsv"
    with data.open("w", newline="") as stream:
        writer = csv.writer(stream, delimiter="\t")
        writer.writerow(HEADER)
        writer.writerows(rows)
    subprocess.run([str(binary), str(data)], cwd=directory, check=True, capture_output=True)
    ids = {}
    for path in (directory / "catalogs" / "cross_ref").glob("*.dat"):
        header, *data = path.read_bytes().splitlines()
        headings = list(re.finditer(rb"\S+", header))
        columns = {key.group().lstrip(b"#"): (key.start(), following.start())
                   for key, following in zip(headings, headings[1:])}
        start, end = columns[b"Gaia_Source_ID"]
        assert b"\t" not in header
        for row in data:
            assert b"\t" not in row
            left, right = columns[b"Catalog_row"]
            identifier = row[left:right].strip().decode()
            source = row[start:end].strip()
            if source:
                assert int(source) not in ids, source
                ids[int(source)] = identifier
    return ids


def main():
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        catalogs = directory / "catalogs"
        (catalogs / "Hipparcos").mkdir(parents=True)
        (catalogs / "Hipparcos" / "tyc_main.dat").touch()
        (catalogs / "CBD").symlink_to(REPO / "catalogs" / "CBD")
        (directory / "consline.dat").symlink_to(REPO / "consline.dat")
        baked = catalogs / "soles_alienorum.dat"
        old = SOURCE + 1
        singleton = SOURCE + 2
        companion = SOURCE + 3
        cutoff = SOURCE + 4
        group = list(range(SOURCE + 5, SOURCE + 46))
        faint_primary = SOURCE + 46
        bright_companion = SOURCE + 47
        zero_magnitude = SOURCE + 48
        faint_row = baked_row(faint_primary, "3", "Faint primary", 11.2)
        baked.write_text(baked_row(old, "1", "Legacy star") +
                         baked_row(singleton, "2", "Singleton") + faint_row)
        rows = [
            (old, 257.82, -32.32, 8.1, 5800, "", ""),
            (singleton, 257.82, -32.32, 3.1, 5800, "", ""),
            (companion, 257.82, -32.32, 8.2, 5800, old, "B"),
            (cutoff, 257.82, -32.32, 10, 5800, "", ""),
            (bright_companion, 257.82, -32.32, 4.2, 5800, faint_primary, "B"),
            (zero_magnitude, 257.82, -32.32, 0, 5800, "", ""),
        ]
        rows.extend((source, 257.82, -32.32, 8.9, 5800, "", "") for source in group)

        first = generate(binary, directory, rows)
        assert set(first) == {old, singleton, companion, faint_primary, bright_companion,
                              zero_magnitude, *group}
        assert first[old] == "1" and first[singleton] == "2" and first[faint_primary] == "3"
        assert all(not first[key] for key in (companion, bright_companion, zero_magnitude, *group))
        assert [line[15:54].strip() for line in baked.read_text().splitlines()] == [
            "Legacy star", "Singleton", "Faint primary"]
        baked.write_text(baked_row(old, "1", "Updated alias") +
                         baked_row(singleton, "2", "Singleton") + faint_row)
        rows[0] = (old, 250, -20, 7.2, 7200, "", "")
        assert generate(binary, directory, reversed(rows)) == first
        rows[0] = (old, 250, -20, 7.2, 7200, faint_primary, "C")
        assert generate(binary, directory, rows) == first

        with baked.open("a") as catalog:
            catalog.write(baked_row(0, "4", "Estimated G passes", 10.1))
            catalog.write(baked_row(0, "5", "Estimated G above cutoff", 10.4))
            catalog.write(baked_row(0, "6", "Visual fallback passes", 9.9, ""))
            catalog.write(baked_row(0, "7", "Visual fallback at cutoff", 10.0, ""))
        generate(binary, directory, rows)
        references = [line[:15].strip() for path in (catalogs / "cross_ref").glob("*.dat")
                      for line in path.read_text().splitlines()[1:] if line[:15].strip()]
        assert references == ["1", "2", "3", "4", "6"], references

        verified = SOURCE + 49
        (catalogs / "GAIA").mkdir()
        (catalogs / "GaiaDR3").mkdir()
        (catalogs / "GAIA" / "catalog.dat").write_text(f"4800|{verified}|\n")
        (catalogs / "GaiaDR3" / "photometry.tsv").write_text(
            f"source_id\tphot_g_mean_mag\n{verified}\t12.1\n")
        with baked.open("a") as catalog:
            catalog.write(baked_row(verified, "8", "Verified Gaia entry", 12.1))
            catalog.write(baked_row(0, "9", "Hipparcos alternate entry", 12.1, hip=4800))
        original = baked.read_bytes()
        generate(binary, directory, rows)
        assert baked.read_bytes() == original
        enriched = catalogs / "cross_ref" / "stellar_measurements.txt"
        sources = {row[15:54].strip(): row[513:533].strip()
                   for row in enriched.read_text().splitlines()}
        assert sources["Verified Gaia entry"] == str(verified)
        assert sources["Hipparcos alternate entry"] == "0"


if __name__ == "__main__":
    main()
