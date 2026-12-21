#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
# The first stable version with a GitHub release; its UI works with an empty
# VITE_CLOUD_API.
first_version=0.5.21
out_dir="$repo_root/build-cloud-ui"
work_dir=""
force=false
upload=false
versions=()

usage() {
    cat <<EOF
usage: $0 [--out-dir <dir>] [--work-dir <dir>] [--force] [--upload] [<version>...]

  <version>         Released version to build (default: each stable
                    release/<version> tag from $first_version)
  --out-dir <dir>   Directory for the tarballs and .sha256 files
                    (default: ${out_dir})
  --work-dir <dir>  Directory in which each tag is exported and built; one
                    version needs 0.5 to 1 GB there, and its export is
                    deleted after its build (default: <out-dir>/work)
  --force           Build a version again when its files in --out-dir
                    match their checksum
  --upload          Attach the files of each version to its GitHub release,
                    unless the release has them and its checksum matches
                    its tarball
EOF
}

fail() {
    echo "$*" >&2
    exit 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out-dir) out_dir="${2:-}"; shift 2 ;;
        --work-dir) work_dir="${2:-}"; shift 2 ;;
        --force) force=true; shift ;;
        --upload) upload=true; shift ;;
        --help|-h) usage; exit 0 ;;
        -*) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
        *) versions+=("$1"); shift ;;
    esac
done

mkdir -p "$out_dir"
out_dir=$(cd "$out_dir" && pwd)
work_dir="${work_dir:-$out_dir/work}"
mkdir -p "$work_dir"
work_dir=$(cd "$work_dir" && pwd)
cd "$repo_root"

if [[ ${#versions[@]} -eq 0 ]]; then
    while read -r version; do
        printf '%s\n' "$first_version" "$version" | sort -C -V && versions+=("$version")
    done < <(git tag -l 'release/*' | sed -n -E 's|^release/([0-9]+\.[0-9]+\.[0-9]+)$|\1|p' | sort -V)
    [[ ${#versions[@]} -gt 0 ]] \
        || fail "no stable release/<version> tag from $first_version; fetch the release tags or name the versions"
fi
for version in "${versions[@]}"; do
    git rev-parse --quiet --verify "refs/tags/release/$version" >/dev/null \
        || fail "there is no tag release/$version"
done
if [[ "$upload" == true ]]; then
    command -v gh >/dev/null 2>&1 || fail "gh is not installed"
    gh auth status >/dev/null 2>&1 || fail "gh is not signed in; run 'gh auth login' first"
fi

export_dir=""
trap '[[ -z "$export_dir" ]] || rm -rf -- "$export_dir"' EXIT
echo ">> versions: ${versions[*]}"

verified() {
    (cd "$out_dir" && [[ -f "$1" && -f "$1.sha256" ]] && sha256sum --check --status "$1.sha256")
}

attached() {
    local assets digest checksum_id checksum
    assets=$(gh api "repos/{owner}/{repo}/releases/tags/release/$1" --jq '.assets[] | "\(.name) \(.id) \(.digest)"') \
        || fail "cannot read the GitHub release release/$1"
    digest=$(awk -v name="$2" '$1 == name { print $3 }' <<<"$assets")
    checksum_id=$(awk -v name="$2.sha256" '$1 == name { print $2 }' <<<"$assets")
    [[ -n "$digest" && -n "$checksum_id" ]] || return 1
    checksum=$(gh api -H 'Accept: application/octet-stream' "repos/{owner}/{repo}/releases/assets/$checksum_id") \
        || fail "cannot download $2.sha256 from release/$1"
    [[ "sha256:${checksum%% *}" == "$digest" ]]
}

for version in "${versions[@]}"; do
    archive="jetkvm-cloud-ui-$version-mini.tar.gz"
    if [[ "$upload" == true && "$force" != true ]] && attached "$version" "$archive"; then
        echo ">> $version: release/$version has $archive and a checksum that matches it"
        continue
    fi
    if [[ "$force" != true ]] && verified "$archive"; then
        echo ">> $version: $out_dir/$archive matches its checksum; not building it again"
    else
        export_dir=$(mktemp -d "$work_dir/release-$version.XXXXXX")
        echo ">> $version: exporting release/$version to $export_dir"
        git archive "release/$version" | tar -x -C "$export_dir"
        (cd "$export_dir/frontend/jetkvm-ui" && HUSKY=0 npm ci)
        tools/build_cloud_ui.sh --version "$version" --out-dir "$out_dir" --source "$export_dir"
        rm -rf -- "$export_dir"
        export_dir=""
    fi

    if [[ "$upload" == true ]]; then
        echo ">> $version: attaching $archive and $archive.sha256 to release/$version"
        # The checksum goes last, so that a cloud that finds it also finds the tarball.
        gh release upload "release/$version" --clobber "$out_dir/$archive"
        gh release upload "release/$version" --clobber "$out_dir/$archive.sha256"
    fi
done

echo "done: ${versions[*]}"
