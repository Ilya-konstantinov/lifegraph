#!/usr/bin/env bash
# Optional local Lean setup for Linux x86_64. Uses only this project's .deps.
set -euo pipefail
cd "$(dirname "$0")/.."
release=lean-4.12.0-linux
archive=".deps/$release.tar.zst"
mkdir -p .deps
if [[ ! -f $archive ]]; then
    curl -fL "https://github.com/leanprover/lean4/releases/download/v4.12.0/$release.tar.zst" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "2659fc3bfb3955c118e727346c4d894799c69cfbbc2238f6d625fd4f5ad2d929  $archive" | sha256sum --check
bin=".deps/$release/bin/lean"
if [[ ! -f $bin ]]; then tar --zstd -xf "$archive" -C .deps; fi
if [[ -f /etc/NIXOS ]]; then
    loader=$("${CXX:-clang++}" -print-file-name=ld-linux-x86-64.so.2)
    if [[ ! -f "$loader" ]]; then echo "Missing native ELF interpreter" >&2; exit 1; fi
    "${PATCHELF:-patchelf}" --set-interpreter "$loader" "$bin"
fi
"$bin" --version
