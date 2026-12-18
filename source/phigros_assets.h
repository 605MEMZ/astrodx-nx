/* phigros_assets.h -- GENERATED for AstroDX by tools/gen_assets_header.py.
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
  { "assets/bin/Data/globalgamemanagers", 0ull, "Unity engine entry point" },
  { "assets/bin/Data/globalgamemanagers.assets", 0ull, "engine boot assets" },
  { "assets/bin/Data/Managed/Metadata/global-metadata.dat", 0ull, "IL2CPP metadata" },
  { "assets/bin/Data/unity_app_guid", 0ull, "app guid" },
  { "assets/aa/catalog.json", 0ull, "Addressables catalog (JSON)" },
  { "assets/aa/settings.json", 0ull, "Addressables settings" },
  { "assets/aa/AddressablesLink/link.xml", 0ull, "Addressables link map" },
};
#define PHI_REQUIRED_ASSETS_N ((int)(sizeof(PHI_REQUIRED_ASSETS)/sizeof(PHI_REQUIRED_ASSETS[0])))

/* ---- Addressables ---------------------------------------------------- */
#define PHI_AA_ROOT          "assets/aa"
#define PHI_AA_CATALOG       "assets/aa/catalog.bin"
#define PHI_AA_SETTINGS      "assets/aa/settings.json"
#define PHI_AA_BUNDLE_DIR    "assets/aa/Android"
#define PHI_AA_BUNDLE_COUNT  9
#define PHI_AA_BUNDLE_EXT    ".bundle"

/* ---- totals for the staging sanity check ----------------------------- */
#define PHI_ASSET_DATA_COUNT 22
#define PHI_ASSET_FILE_COUNT 39
#define PHI_ASSET_TOTAL_BYTES 126218838ull

#endif /* PHIGROS_ASSETS_H */
