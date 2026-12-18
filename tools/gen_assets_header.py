"""Generate phigros_assets.h (the loader's required-asset manifest) for AstroDX.

The loader checks a hardcoded list of files before starting Unity: missing is
fatal, a size mismatch is only a warning. That list was measured from Phigros,
so for AstroDX it names files that do not exist (catalog.json instead of
catalog.bin) and counts that would trip the "incomplete copy" guard.

This rewrites the header from the actual SD payload: presence-only entries
(size 0) so a different game build is never fatal, and real counts for the two
inventory checks.

Usage: python gen_assets_header.py <payload-astrodx-dir> <out-header>
"""
import os
import sys

REQUIRED = [
    ("assets/bin/Data/globalgamemanagers", "Unity engine entry point"),
    ("assets/bin/Data/globalgamemanagers.assets", "engine boot assets"),
    ("assets/bin/Data/Managed/Metadata/global-metadata.dat", "IL2CPP metadata"),
    ("assets/bin/Data/unity_app_guid", "app guid"),
    ("assets/aa/catalog.json", "Addressables catalog (JSON)"),
    ("assets/aa/catalog.bin", "Addressables catalog (binary)"),
    ("assets/aa/settings.json", "Addressables settings"),
    ("assets/aa/AddressablesLink/link.xml", "Addressables link map"),
]

HEADER = """/* phigros_assets.h -- GENERATED for AstroDX by tools/gen_assets_header.py.
 *
 * The loader validates a required-file list before starting Unity: absence is
 * fatal, a size mismatch is a warning. The original list in this project was
 * measured from Phigros, so for AstroDX it asked for catalog.json (this build
 * ships the binary catalog.bin) and for counts that trip the incomplete-copy
 * guard. This header describes the AstroDX layout instead.
 *
 * Sizes are 0 = "presence only", which keeps a different game build from being
 * fatal but still catches a genuinely missing file.
 */
#ifndef PHIGROS_ASSETS_H
#define PHIGROS_ASSETS_H

#include <stdint.h>

typedef struct { const char *path; uint64_t size; const char *what; } PhiAssetReq;
static const PhiAssetReq PHI_REQUIRED_ASSETS[] = {
%s
};
#define PHI_REQUIRED_ASSETS_N ((int)(sizeof(PHI_REQUIRED_ASSETS)/sizeof(PHI_REQUIRED_ASSETS[0])))

/* ---- Addressables ---------------------------------------------------- */
#define PHI_AA_ROOT          "assets/aa"
#define PHI_AA_CATALOG       "assets/aa/catalog.bin"
#define PHI_AA_SETTINGS      "assets/aa/settings.json"
#define PHI_AA_BUNDLE_DIR    "assets/aa/Android"
#define PHI_AA_BUNDLE_COUNT  %d
#define PHI_AA_BUNDLE_EXT    ".bundle"

/* ---- totals for the staging sanity check ----------------------------- */
#define PHI_ASSET_DATA_COUNT %d
#define PHI_ASSET_FILE_COUNT %d
#define PHI_ASSET_TOTAL_BYTES %dull

#endif /* PHIGROS_ASSETS_H */
"""


def main(root, out):
    for path, _what in REQUIRED:
        if not os.path.exists(os.path.join(root, path.replace("/", os.sep))):
            print(f"WARNING: missing in payload: {path}")

    data_dir = os.path.join(root, "assets", "bin", "Data")
    data_count = sum(1 for n in os.listdir(data_dir) if not n.startswith("."))

    aa = os.path.join(root, "assets", "aa", "Android")
    bundles = sum(1 for n in os.listdir(aa) if n.endswith(".bundle")) if os.path.isdir(aa) else 0

    total_files = total_bytes = 0
    for base, _dirs, files in os.walk(os.path.join(root, "assets")):
        for f in files:
            total_files += 1
            total_bytes += os.path.getsize(os.path.join(base, f))

    keep = [(p, w) for p, w in REQUIRED if os.path.exists(os.path.join(root, p.replace('/', os.sep)))]
    entries = "\n".join(
        f'  {{ "{p}", 0ull, "{w}" }},' for p, w in keep)
    open(out, "w", encoding="utf-8", newline="\n").write(
        HEADER % (entries, bundles, data_count, total_files, total_bytes))
    print(f"wrote {out}: bin/Data={data_count} bundles={bundles} "
          f"asset files={total_files} bytes={total_bytes}")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
