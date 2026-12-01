"""Compare the published stellar IDs with the bundled source cross-reference."""

import argparse
import csv
import re
from collections import Counter, defaultdict
from pathlib import Path


RANKED = re.compile(r"^(?:-?\d+|V)[bcwyorp] [A-Za-z]{3}(?: (?:\d+|x[0-9a-f]+))?$")
BAKED_IDS = (("HD", 113, 119), ("HIP", 120, 126), ("Gaia", 513, 533))


def fields(row, columns):
    for source, start, end in columns:
        value = row[start:end].strip()
        if value.isdigit() and int(value) > 0:
            yield source, int(value)


def records(path):
    with path.open("rb") as source:
        yield from (row for row in source if row.strip() and not row.startswith(b"#"))

def cross_reference_columns(header):
    headings = list(re.finditer(rb"\S+", header))
    return {heading.group().lstrip(b"#"): (heading.start(), following.start())
            for heading, following in zip(headings, headings[1:])}


def cross_reference_id(row, columns):
    start, end = columns[b"Alienorum_ID"]
    # Older snapshots put overflowing IDs in a separate tab-delimited field.
    legacy_extension = row.partition(b"\t")[2].partition(b"\t")[0]
    return legacy_extension or row[start:end].strip()


def primary_id_key(identifier):
    prefix, marker, digits = identifier.partition(" x")
    return prefix + marker + (digits.lstrip("0") or "0") if marker else identifier


def audit(catalogs, crosswalk):
    counts = Counter()
    index = defaultdict(set)
    hipparcos_ids = defaultdict(set)
    henry_draper_ids = set()
    for row in records(catalogs / "soles_alienorum.dat"):
        extra = row[655:].partition(b"\tAID1\t")[2].partition(b"\t")[0]
        name = (extra or row[:14]).decode("ascii", errors="replace").strip()
        for _, identifier in fields(row, (("HIP", 120, 126),)):
            hipparcos_ids[identifier].add(name)
        henry_draper_ids.update(identifier for _, identifier in fields(row, (("HD", 113, 119),)))
        if not RANKED.fullmatch(name):
            continue
        counts["App ranked primaries"] += 1
        key = (name, row[15:54].strip().decode("utf-8", errors="replace"))
        for identifier in fields(row, BAKED_IDS):
            index[identifier].add(key)

    for path in sorted((catalogs / "cross_ref").glob("*.dat")):
        with path.open("rb") as source:
            columns = cross_reference_columns(source.readline())
        reference_ids = [(label, *columns[heading]) for label, heading in
                         (("HD", b"HD"), ("HIP", b"HIP"), ("Gaia", b"Gaia_Source_ID"))]
        for row in records(path):
            name = cross_reference_id(row, columns).decode("ascii", errors="replace").strip()
            if not RANKED.fullmatch(name):
                continue
            counts["Cross-reference ranked primaries"] += 1
            identifiers = list(fields(row, reference_ids))
            matches = set().union(*(index.get(identifier, set()) for identifier in identifiers))
            if len(matches) != 1:
                counts["Cross-reference ambiguous or unmatched"] += 1
                continue
            current, star = matches.pop()
            counts["Cross-reference unique matches"] += 1
            if primary_id_key(current) == primary_id_key(name):
                continue
            counts["Cross-reference with differing ID"] += 1
            if crosswalk is not None:
                crosswalk.writerow((current, name, star, ", ".join(f"{source} {value}" for source, value in identifiers)))

    hipparcos = catalogs / "Hipparcos" / "hip_main.dat"
    if hipparcos.is_file():
        for row in records(hipparcos):
            parts = row.split(b"|", 6)
            if len(parts) < 6:
                continue
            try:
                identifier, magnitude = int(parts[1]), float(parts[5])
            except ValueError:
                continue
            if magnitude >= 10:
                continue
            counts["Hipparcos V below 10"] += 1
            identifiers = hipparcos_ids.get(identifier)
            if identifiers is None:
                counts["Hipparcos number absent from app catalog"] += 1
                if any(value in henry_draper_ids for _, value in fields(row, (("HD", 390, 396),))):
                    counts["Absent Hipparcos number with an HD counterpart"] += 1
            elif not any(identifiers):
                counts["Hipparcos number with only blank app IDs"] += 1
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalogs", type=Path, default=Path("catalogs"))
    parser.add_argument("--crosswalk", type=Path, help="Write differing IDs and source identifiers as a TSV")
    args = parser.parse_args()
    if args.crosswalk is None:
        result = audit(args.catalogs, None)
    else:
        with args.crosswalk.open("x", encoding="utf-8", newline="") as output:
            writer = csv.writer(output, delimiter="\t")
            writer.writerow(("App ID", "Bundled cross-reference ID", "App object", "Cross-reference identifiers"))
            result = audit(args.catalogs, writer)
    for label, count in result.items():
        print(f"{label}: {count:,}")


if __name__ == "__main__":
    main()
