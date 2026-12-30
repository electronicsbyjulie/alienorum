"""Rebuild the offline observation catalog from public tables and reviewed papers."""
import argparse
import collections
import csv
import json
import datetime
import heapq
import math
import statistics
import pathlib
import re
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
TAP = "https://exoplanetarchive.ipac.caltech.edu/TAP/sync?query=select+"
FIELDS = ("pl_ratror", "pl_trandep", "pl_occdep", "st_rotp", "pl_projobliq", "st_rad")
COLUMNS = ["pl_name", "pl_orbper"] + [k + suffix for k in FIELDS for suffix in ("", "err1", "err2", "lim")]
URLS = dict(ps=TAP + ",".join(COLUMNS) + "+from+pscomppars&format=csv")
for table in ("spectra", "transitspec", "emissionspec"):
    URLS[table] = TAP + "*+from+" + table + "&format=csv"
URLS["sky"] = TAP + "pl_name,ra,dec,pl_orbper+from+pscomppars&format=csv"
URLS["mass"] = TAP + "pl_name,hostname,pl_rade,pl_radelim,pl_bmasse,pl_bmasselim,pl_bmassprov,pl_orbper,tran_flag+from+pscomppars&format=csv"
URLS["eu-full"] = "https://exoplanet.eu/catalog/csv/"


def key(name):
    # Match the catalog's component-A shorthand without dropping component B.
    name = re.sub(r" A ?([b-z])$", r" \1", name.strip())
    return re.sub("^gj", "gl", re.sub(r"[\s_-]", "", name.lower()))


def read(directory, source):
    path = directory / ("obs-" + source)
    if not path.exists():
        with urllib.request.urlopen(URLS[source], timeout=240) as response:
            data = response.read()
        path.write_bytes(data)
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = list(csv.DictReader(stream))
    if not rows or any(None in row or None in row.values() for row in rows):
        raise ValueError("Incomplete table " + source)
    return rows


def number(value):
    if not value:
        return None
    result = float(value.rstrip("?"))
    return result if math.isfinite(result) else None


def measurement(row, field):
    result = dict(value=number(row[field]))
    for suffix, label in (("err1", "upper"), ("err2", "lower"), ("lim", "limit")):
        value = number(row[field + suffix])
        if value is not None and (suffix != "lim" or value):
            result[label] = abs(value) if suffix != "lim" else int(value)
    return result


def reviewed(records):
    # Brightness temperatures are band-dependent. Each array is [K, sigma K].
    def add(name, paper, **values):
        record = records[key(name)]
        record.setdefault("name", name)
        record.setdefault("studies", []).append(dict(arxiv=paper, **values))

    for planet in ("TOI-836 b", "LHS 475 b", "GJ 341 b", "L 98-59 c"):
        add(planet, "2507.00933", H2_rich="disfavored")
    add("TRAPPIST-1 e", "2509.05414", H2_rich="disfavored", H2_min=.80)
    add("LHS 1140 b", "2406.15136", H2_rich="disfavored")
    add("K2-18 b", "2309.05566", H2_rich="favored", reported=["CH4", "CO2"])
    add("K2-18 b", "2501.18477", reported=["CH4"], disputed=["CO2", "DMS"],
        log10_mixing=dict(CH4=[-1.15, .40, .52]))
    add("TOI-270 d", "2511.13830", H2_rich="favored", reported=["CH4", "CO2"],
        log10_mixing=dict(CH4=[-1.86, .30, .29], CO2=[-1.71, .38, .66]))
    add("LHS 3844 b", "1908.06834", day_K=[1040, 40], night_upper_K=710, pressure_above_Pa=1e6)
    add("GJ 1132 b", "2408.13340", day_K=[709, 31], disfavored=[
        dict(min_Pa=10, max_Pa=1e7, CO2=.01), dict(min_Pa=1e5, max_Pa=1e7, H2O=.01),
        dict(min_Pa=1e7, CO2=1e-6), dict(min_Pa=1e7, H2O=1e-6)])
    add("GJ 486 b", "2408.15123", day_K=[865, 14], disfavored=[
        dict(min_Pa=1e5, CO2=.0001), dict(min_Pa=1e5, H2O=.0001)])
    add("GJ 1214 b", "2305.06240", day_K=[553, 9], night_K=[437, 19], Bond=[.51, .06, .06])
    # Schwartz et al. Table 1, phase-offset fits. WASP-12 has competing reductions.
    for name, day, night, bond in [
        ("HAT-P-7 b", [2612, 93], [1236, 178], [.25, .11, .13]),
        ("HD 149026 b", [1737, 75], [1127, 251], [.43, .13, .19]),
        ("HD 189733 b", [1163, 37], [953, 44], [.41, .07, .07]),
        ("HD 209458 b", [1483, 51], [1058, 92], [.46, .08, .11]),
        ("WASP-14 b", [2193, 116], [1262, 95], [.14, .16, .14]),
        ("WASP-18 b", [2905, 111], [662, 378], [.16, .15, .16]),
        ("WASP-19 b", [2407, 82], [1069, 200], [.30, .10, .12])]:
        add(name, "1707.05790", day_K=day, night_K=night, Bond=bond)
    add("WASP-43 b", "1707.05790", day_K=[1667, 56], night_upper_K=430, Bond=[.27, .15, .18])


def mass_analogues(records, rows):
    # A reference for formation only. The radius likelihood would be counted
    # twice if this conditional mass distribution were also a structural prior.
    targets = []
    for row in rows:
        radius = number(row["pl_rade"])
        period = number(row["pl_orbper"])
        if row["tran_flag"] != "1" or number(row["pl_radelim"]) or not radius or radius <= 0 or not period or period <= 0:
            continue
        mass = number(row["pl_bmasse"]) if row["pl_bmassprov"] == "Mass" and not number(row["pl_bmasselim"]) else None
        targets.append((row["hostname"], math.log(radius), math.log(period), mass, row["pl_name"]))
    train = [x for x in targets if x[3] and x[3] > 0]
    errors = collections.defaultdict(list)
    for host, radius, period, actual, name in targets:
        # Prefer similar sizes. A factor ten in period counts like 20% in radius.
        peers = heapq.nsmallest(31, (((r-radius)**2 + (.08*(p-period))**2, mass)
            for h, r, p, mass, _ in train if h != host and abs(r-radius) <= math.log(1.3)))
        if len(peers) < 11:
            continue
        masses = sorted(m for _, m in peers)
        lower, center, upper = statistics.quantiles(masses, n=4, method="inclusive")
        rec = records[key(name)]
        rec.setdefault("name", name)
        rec.setdefault("period_days", round(math.exp(period), 9))
        rec["analogs"] = dict(radius_earth=round(math.exp(radius), 7), count=len(peers),
                              median_earth=center, q1=lower, q3=upper)
        if actual and actual > 0:
            for group in ("all", "below_2R" if radius < math.log(2) else "2R_and_above"):
                errors[group].append((max(center/actual, actual/center), lower <= actual <= upper))
    report = dict()
    for group, pairs in errors.items():
        report[group] = dict(held_out=len(pairs), median_error_factor=statistics.median(x for x, _ in pairs),
                             within_factor_two=statistics.mean(x <= 2 for x, _ in pairs),
                             inside_peer_IQR=statistics.mean(y for _, y in pairs))
    print("Host-excluded predictions", report)
    return report


def build(directory):
    records = collections.defaultdict(dict)
    for row in read(directory, "ps"):
        obs = dict()
        for field, label in zip(FIELDS, ("radius_ratio", "transit_percent", "eclipse_percent",
                                         "rotation_days", "projected_obliquity_deg", "star_radius_solar")):
            if row[field]:
                obs[label] = measurement(row, field)
        if not obs.keys() - {"rotation_days", "star_radius_solar"}:
            continue
        record = records[key(row["pl_name"])]
        if record:
            raise ValueError("Ambiguous NASA designation " + row["pl_name"])
        record.update(name=row["pl_name"], NASA=obs)
        if row["pl_orbper"]:
            record["period_days"] = number(row["pl_orbper"])
    for row in read(directory, "eu-full"):
        obs = dict()
        if row["molecules"]:
            obs["species_listed"] = [s.strip() for s in row["molecules"].split(",") if s.strip()]
        for field in ("temp_measured", "geometric_albedo", "hot_point_lon"):
            if row[field]:
                obs[field] = number(row[field])
                for side in ("min", "max"):
                    error = field + "_error_" + side
                    if row.get(error):
                        obs[error] = number(row[error])
        if not obs:
            continue
        record = records[key(row["name"])]
        period = number(row["orbital_period"])
        if period and "period_days" in record and not math.isclose(period, record["period_days"], rel_tol=.02):
            raise ValueError("Period conflict " + row["name"])
        if period:
            record.setdefault("period_days", period)
        record.setdefault("name", row["name"])
        if row["ra"] and row["dec"]:
            record["position_deg"] = [number(row["ra"]), number(row["dec"])]
        obs.update(name=row["name"], updated=row["updated"])
        record["EU"] = obs
    for row in read(directory, "spectra"):
        record = records[key(row["pl_name"])]
        record.setdefault("name", row["pl_name"])
        spectra = record.setdefault("spectra", dict())
        group = spectra.setdefault(row["spec_type"], dict(count=0, bibcodes=[]))
        group["count"] += 1
        if row["bibcode"] and row["bibcode"] not in group["bibcodes"]:
            group["bibcodes"].append(row["bibcode"])
    # Distinguish broadband parameters from wavelength-specific measurements.
    for source, fields in (("transitspec", ("plnratror", "plntransdep", "plnradj")),
                           ("emissionspec", ("espbritemp", "especlipdep"))):
        groups = collections.defaultdict(list)
        for row in read(directory, source):
            for field in fields:
                if not row[field] or number(row[field + "lim"]):
                    continue
                groups[row["plntname"], field].append((number(row["centralwavelng"]), measurement(row, field)))
        for (name, field), points in groups.items():
            record = records[key(name)]
            record.setdefault("name", name)
            points.sort(key=lambda p: p[1]["value"])
            # Keep actual samples nearest the median, and extrema with their uncertainties.
            samples = []
            for index in sorted({0, len(points) // 2, len(points) - 1}):
                wave, obs = points[index]
                samples.append(dict(um=wave, **obs))
            record[field] = dict(count=len(points), samples=samples)
    reviewed(records)
    return records


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=pathlib.Path, help="Cache directory for source CSVs")
    options = parser.parse_args()
    options.directory.mkdir(exist_ok=True, parents=True)
    catalog = build(options.directory)
    validation = mass_analogues(catalog, read(options.directory, "mass"))
    for row in read(options.directory, "sky"):
        record = catalog.get(key(row["pl_name"]))
        if record and row["ra"] and row["dec"]:
            record.setdefault("position_deg", [number(row["ra"]), number(row["dec"])])
            if row["pl_orbper"]:
                record.setdefault("period_days", number(row["pl_orbper"]))
    output = ROOT / "catalogs/planet_observations.json"
    dates = {k: datetime.datetime.fromtimestamp((options.directory / ("obs-" + k)).stat().st_mtime,
             datetime.timezone.utc).date().isoformat() for k in URLS}
    metadata = dict(schema=1, sources=URLS, snapshot_utc=dates, validation=validation)
    # Keep each target on its own line so catalog changes are reviewable.
    def encode(obj):
        return json.dumps(obj, sort_keys=True, allow_nan=False, separators=(",", ":"))

    lines = [encode(name) + ":" + encode(record) for name, record in sorted(catalog.items())]
    content = encode(metadata)[:-1] + ',"records":{' + "\n" + ",\n".join(lines) + "\n}}\n"
    json.loads(content)
    output.write_text(content, encoding="utf-8")
    print(len(catalog), collections.Counter(k for r in catalog.values() for k in r))
