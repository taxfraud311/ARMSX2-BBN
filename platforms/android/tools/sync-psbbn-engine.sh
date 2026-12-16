#!/bin/bash
# Copies the PSBBN engine from a checkout of the standalone launcher into the fork's native tree.
# The fork carries its own copy (app/src/main/cpp/psbbn/engine), so building never needs this.
# Usage: tools/sync-psbbn-engine.sh <psbbn-android checkout>   (or set PSBBN_ENGINE_SRC)
set -euo pipefail
root=${1:-${PSBBN_ENGINE_SRC:-}}
if [ -z "$root" ]; then echo "usage: $0 <psbbn-android checkout>" >&2; exit 2; fi
src=$root/engine
dst=$(cd "$(dirname "$0")/.." && pwd)/app/src/main/cpp/psbbn/engine
mkdir -p "$dst"
rsync -a --delete --exclude '._*' --include '*/' --include '*.cpp' --include '*.h' --exclude '*' "$src/" "$dst/"
echo "engine synced: $(ls "$dst" | wc -l | tr -d ' ') files"
