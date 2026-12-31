#!/usr/bin/env bash
# Usage: apply_patches.sh <nuttx_repo> <apps_repo> <vendor_espressif_repo>
# Checks every patch with `git apply --check` BEFORE applying anything, per repo.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"

if [ "$#" -ne 3 ]; then
  echo "Usage: $0 <nuttx_repo> <apps_repo> <vendor_espressif_repo>" >&2
  exit 2
fi

apply_repo() {
  local repo="$1" dir="$2"
  shopt -s nullglob
  local files=("$dir"/*.patch)
  [ "${#files[@]}" -gt 0 ] || return 0
  for p in "${files[@]}"; do
    echo "Checking & applying $(basename "$p") -> $repo"
    (cd "$repo" && git apply --check "$p" && git apply "$p") || { echo "Patch failed: $p" >&2; exit 1; }
  done
}

apply_repo "$1" "$HERE/patches/nuttx"
apply_repo "$2" "$HERE/patches/apps"
apply_repo "$3" "$HERE/patches/vendor-espressif"
echo "All patches applied cleanly."
