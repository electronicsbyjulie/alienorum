"""Exercise bright Gaia imports and permanent IDs through the generator."""

import csv
from pathlib import Path
import subprocess
import sys
import tempfile
from audit_alienorum_ids import cross_reference_columns, cross_reference_id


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
        columns = cross_reference_columns(header)
        start, end = columns[b"Gaia_Source_ID"]
        assert b"\t" not in header
        for row in data:
            assert b"\t" not in row
            identifier = cross_reference_id(row, columns).decode()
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
        faint_row = baked_row(faint_primary, "", "Faint primary", 11.2)
        baked.write_text(baked_row(old, "8y Sco 1", "Legacy star") +
                         baked_row(singleton, "3y Sco", "Singleton") + faint_row)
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
        assert len(set(first.values())) == len(first)
        assert first[old].startswith("8y Sco x"), first[old]
        assert first[companion] == first[old] + " B"
        assert first[singleton] == "3y Sco"
        assert first[bright_companion] == first[faint_primary] + " B"
        assert any(len(first[source].rsplit(" x", 1)[1]) > 1 for source in group)
        assert [line[15:54].strip() for line in baked.read_text().splitlines()] == [
            "Singleton", "Legacy star", "Faint primary"]

        baked.write_text(baked_row(old, first[old], "Updated alias") +
                         baked_row(singleton, first[singleton], "Singleton") + faint_row)
        rows[0] = (old, 250, -20, 7.2, 7200, "", "")
        second = generate(binary, directory, reversed(rows))
        assert second[old] == first[old]
        assert second[companion] == first[companion]
        assert second[singleton] == first[singleton]
        assert len(set(second.values())) == len(second)

        baked.write_text(baked_row(singleton, second[singleton], "Singleton") + faint_row)
        rows[0] = (old, 250, -20, 7.2, 7200, faint_primary, "C")
        third = generate(binary, directory, rows)
        assert third[old] == first[old]
        assert third[companion] == first[companion]
        assert third[singleton] == first[singleton]

        with baked.open("a") as catalog:
            catalog.write(baked_row(0, "", "Estimated G passes", 10.1))
            catalog.write(baked_row(0, "", "Estimated G above cutoff", 10.4))
            catalog.write(baked_row(0, "", "Visual fallback passes", 9.9, ""))
            catalog.write(baked_row(0, "", "Visual fallback at cutoff", 10.0, ""))
        generate(binary, directory, rows)
        fallback = {row[15:54].strip(): row[:14].strip()
                    for row in baked.read_text().splitlines()}
        assert fallback["Estimated G passes"]
        assert not fallback["Estimated G above cutoff"]
        assert fallback["Visual fallback passes"]
        assert not fallback["Visual fallback at cutoff"]

        verified = SOURCE + 49
        (catalogs / "GAIA").mkdir()
        (catalogs / "GaiaDR3").mkdir()
        (catalogs / "GAIA" / "catalog.dat").write_text(f"4800|{verified}|\n")
        (catalogs / "GaiaDR3" / "photometry.tsv").write_text(
            f"source_id\tphot_g_mean_mag\n{verified}\t12.1\n")
        with baked.open("a") as catalog:
            catalog.write(baked_row(verified, "", "Verified Gaia entry", 12.1))
            catalog.write(baked_row(0, "", "Hipparcos alternate entry", 12.1, hip=4800))
        generate(binary, directory, rows)
        sources = {row[15:54].strip(): row[513:533].strip()
                   for row in baked.read_text().splitlines()}
        assert sources["Verified Gaia entry"] == str(verified)
        assert sources["Hipparcos alternate entry"] == "0"


def check_reservation_rejections(binary):
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        catalogs = directory / "catalogs"
        (catalogs / "Hipparcos").mkdir(parents=True)
        (catalogs / "Hipparcos" / "tyc_main.dat").touch()
        (catalogs / "CBD").symlink_to(REPO / "catalogs" / "CBD")
        (directory / "consline.dat").symlink_to(REPO / "consline.dat")
        data = directory / "bright.tsv"
        with data.open("w", newline="") as stream:
            writer = csv.writer(stream, delimiter="\t")
            writer.writerow(HEADER)
            writer.writerow((SOURCE, 257.82, -32.32, 8.1, 5800, "", ""))
        baked = catalogs / "soles_alienorum.dat"
        reservations = catalogs / "alienorum_id_reservations.tsv"
        baked.write_text(baked_row(SOURCE, "8y Sco xc0", "Conflicting source"))
        reservations.write_text(f'"8y Sco xc0"\t{SOURCE + 1}\n')
        published = baked.read_bytes(), reservations.read_bytes()

        for args, diagnostic in (
            (["--reassign-draft-ids", str(data)], b"Unknown option"),
            ([str(data)], b"Permanent ID belongs to another Gaia source"),
        ):
            result = subprocess.run([str(binary), *args], cwd=directory, capture_output=True)
            assert result.returncode != 0
            assert diagnostic in result.stderr, result.stderr
            assert (baked.read_bytes(), reservations.read_bytes()) == published


if __name__ == "__main__":
    main()
    check_reservation_rejections(Path(sys.argv[1]).resolve())
