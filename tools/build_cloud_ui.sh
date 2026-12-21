#!/usr/bin/env bash
# A self-hosted cloud downloads these files from the GitHub release of
# release/<version>, checks the tarball with the .sha256 file and serves the
# build at /v/<version>-mini/, so their names and layout are its contract:
#
#   jetkvm-cloud-ui-<version>-mini.tar.gz         build at the root
#   jetkvm-cloud-ui-<version>-mini.tar.gz.sha256  sha256sum line
set -euo pipefail

source_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
version=""
out_dir=""

usage() {
    cat <<EOF
usage: $0 --version <semver> --out-dir <dir> [--source <dir>]

  --version <semver>  Firmware version, 0.5.1 or 0.5.1-dev202609191200
  --out-dir <dir>     Directory for the tarball and its .sha256 file
  --source <dir>      Checkout to build, with frontend/jetkvm-ui/node_modules
                      installed (default: ${source_root})
EOF
}

fail() {
    echo "$*" >&2
    exit 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) version="${2:-}"; shift 2 ;;
        --out-dir) out_dir="${2:-}"; shift 2 ;;
        --source) source_root="${2:-}"; shift 2 ;;
        --help|-h) usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -z "$version" || -z "$out_dir" ]]; then
    usage >&2
    exit 2
fi
number='(0|[1-9][0-9]*)'
if ! [[ "$version" =~ ^$number\.$number\.$number(-dev[0-9]{12})?$ ]]; then
    echo "version must be X.Y.Z or X.Y.Z-dev<yyyymmddHHMM>: $version" >&2
    exit 2
fi
cloud_version="$version-mini"
archive="jetkvm-cloud-ui-$cloud_version.tar.gz"
ui_dir="$source_root/frontend/jetkvm-ui"

[[ -d "$ui_dir/node_modules" ]] || fail "$ui_dir/node_modules is missing; run 'HUSKY=0 npm ci' there first"
variables=$(compgen -e VITE_ || true)
[[ -z "$variables" ]] || fail "the environment sets Vite variables, which the UI build would take: $variables"

mkdir -p "$out_dir"
out_dir=$(cd "$out_dir" && pwd)
rm -f "$out_dir/$archive.sha256"
build_dir=$(mktemp -d "$out_dir/.build.XXXXXX")
trap 'rm -rf -- "$build_dir"' EXIT

echo ">> building the self-hosted cloud UI at /v/$cloud_version/"
(cd "$ui_dir" && VITE_CLOUD_API='' VITE_CLOUD_ENABLE_VERSIONED_UI=true npm run build:prod -- \
    --base="/v/$cloud_version/" --outDir "$build_dir" --emptyOutDir)
[[ -f "$build_dir/index.html" ]] || fail "the self-hosted cloud UI build wrote no index.html"

(cd "$build_dir" && tar --sort=name --owner=0 --group=0 --numeric-owner -czf "$out_dir/$archive.tmp" -- *)
cd "$out_dir"
mv "$archive.tmp" "$archive"
sha256sum "$archive" > "$archive.sha256.tmp"
mv "$archive.sha256.tmp" "$archive.sha256"
echo "built $out_dir/$archive"
