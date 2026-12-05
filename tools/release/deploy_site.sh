#!/usr/bin/env bash
# Publishes optumssc.com (the Cloudflare Pages project "optumssc"): the site from site/, with the current
# downloads from dist/ (tools/release/build.sh) under /downloads/. The downloads aren't kept in git; this
# puts them beside the site at deploy time. Needs a logged-in wrangler.
#
#   tools/release/deploy_site.sh        (from the repository root)
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION=$(grep -o 'set(OPTUM_AUDIT_VERSION [0-9.]*' Core/CMakeLists.txt | awk '{print $2}')
for f in "optum-audit-$VERSION-linux-x86_64.tar.gz" "optum-audit-$VERSION-windows-x86_64.zip" SHA256SUMS; do
  [ -f "dist/$f" ] || { echo "dist/$f is missing: build it first (tools/release/build.sh)" >&2; exit 1; }
done
(cd dist && sha256sum -c SHA256SUMS)
grep -q "downloads/optum-audit-$VERSION-" site/index.html || { echo "site/index.html doesn't link version $VERSION" >&2; exit 1; }
notes="tools/release/notes/$VERSION.txt"
[ -s "$notes" ] || { echo "$notes is missing: what's new in $VERSION, a line each" >&2; exit 1; }
out=$(mktemp -d)
cp -r site "$out/site"
rm -f "$out/site/README.md"
mkdir -p "$out/site/downloads"
cp "dist/optum-audit-$VERSION-linux-x86_64.tar.gz" "dist/optum-audit-$VERSION-windows-x86_64.zip" dist/SHA256SUMS "$out/site/downloads/"
# What the app's new-version check reads (only if its person said yes): the version, what's new, the files.
python3 - "$VERSION" "$notes" "$out/site/downloads/latest.json" <<'PY'
import json, sys, datetime
version, notes, out = sys.argv[1:]
sums = dict(reversed(l.split()) for l in open("dist/SHA256SUMS") if l.strip())
files = {"linux": f"optum-audit-{version}-linux-x86_64.tar.gz", "windows": f"optum-audit-{version}-windows-x86_64.zip"}
json.dump({"version": version, "released": datetime.date.today().isoformat(),
           "notes": [l.strip() for l in open(notes) if l.strip()],
           "page": "https://optumssc.com/#download",
           "downloads": {k: {"file": "downloads/" + f, "sha256": sums[f]} for k, f in files.items()}}, open(out, "w"), indent=1)
PY
(cd "$out" && "${WRANGLER:-wrangler}" pages deploy site --project-name optumssc --branch main --commit-dirty=true)
