"""Convert the Yale Bright Star Catalogue into the star list MapGlobe bundles.

Usage (from the project folder):
    py -3.14 -I tools/make_stars.py path/to/catalog.gz data/bsc5_stars.csv

The input is catalog.gz of the Bright Star Catalogue, 5th Revised Ed. (Hoffleit & Warren
1991), CDS catalogue V/50, from https://cdsarc.cds.unistra.fr/ftp/cats/V/50/ or a
mirror of it. The output is a small CSV file that the C++ core reads
(globe_stars::read_catalogue): lines starting with # are notes, then a header row and one
row per star:

    hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v

hr is the catalogue number; name the Flamsteed number, Bayer letter and constellation as
the catalogue abbreviates them, with a space between (such as "58 Alp Ori"; may be
empty); ra and dec the J2000 position in degrees (FK5,
equinox and epoch J2000.0); pm_ra and pm_dec the yearly proper motion in arcseconds
(pm_ra is the motion on the sky, cos(dec) d(ra)/dt, as the catalogue gives it; 0 when
the catalogue has none); vmag the visual magnitude; b_v the B-V colour index, empty when
the catalogue has none. The 14 entries without a position (novae and objects that were
removed) are left out. Standard library only.
"""

import gzip
import sys


def field(line, first, last):
    """The text in byte columns first..last (counted from 1, as the catalogue's ReadMe
    counts them), without the spaces around it."""
    return line[first - 1:last].strip()


def number(text, default=None):
    return float(text) if text else default


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    with gzip.open(sys.argv[1], "rt", encoding="ascii") as source:
        lines = source.read().splitlines()
    rows = []
    for line in lines:
        line = line.ljust(197)
        ra_h = field(line, 76, 77)
        vmag = field(line, 103, 107)
        if not ra_h or not vmag:
            continue
        hr = int(field(line, 1, 4))
        name = " ".join(part for part in (field(line, 5, 7), field(line, 8, 11),
                                          field(line, 12, 14)) if part)
        ra = 15.0 * (int(ra_h) + int(field(line, 78, 79)) / 60.0
                     + float(field(line, 80, 83)) / 3600.0)
        dec = (int(field(line, 85, 86)) + int(field(line, 87, 88)) / 60.0
               + int(field(line, 89, 90)) / 3600.0)
        if field(line, 84, 84) == "-":
            dec = -dec
        pm_ra = number(field(line, 149, 154), 0.0)
        pm_dec = number(field(line, 155, 160), 0.0)
        b_v = field(line, 110, 114)
        rows.append("%d,%s,%.5f,%.5f,%.3f,%.3f,%.2f,%s" % (
            hr, name, ra, dec, pm_ra, pm_dec, float(vmag),
            ("%.2f" % float(b_v)) if b_v else ""))
    with open(sys.argv[2], "w", encoding="ascii", newline="\n") as out:
        out.write("# Yale Bright Star Catalogue, 5th Revised Ed. (Hoffleit & Warren 1991),\n")
        out.write("# CDS catalogue V/50, from the Astronomical Data Center at NASA/GSFC and\n")
        out.write("# CDS Strasbourg. Made by tools/make_stars.py; see that file for the columns.\n")
        out.write("# Positions J2000 (FK5) in degrees; proper motions in arcsec per year.\n")
        out.write("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n")
        for row in rows:
            out.write(row + "\n")
    print("%d stars written to %s" % (len(rows), sys.argv[2]))


if __name__ == "__main__":
    main()
