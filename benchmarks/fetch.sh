#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/public
cd build/public
fetch() {
  local tarball="$2.tgz"
  if [[ ! -f $tarball ]]; then
    curl -fsSL "https://codeload.github.com/$1/tar.gz/refs/tags/$2" -o "$tarball"
  fi
  echo "$3  $tarball" | sha256sum --check
  if [[ ! -d "${1##*/}-${2#v}" ]]; then tar xzf "$tarball"; fi
}
fetch google/leveldb 1.23 9a37f8a6174f09bd622bc723b55881dc541cd50747cbd08831c2a82d620f6d76
fetch gabime/spdlog v1.14.1 1586508029a7d0670dfcb2d97575dcdc242d3868a259742b69f100801ab4e16b
