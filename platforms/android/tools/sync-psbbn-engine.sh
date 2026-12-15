#!/bin/bash
# Copies the PSBBN engine (shared with the standalone launcher) into the fork's native tree.
# Usage: tools/sync-psbbn-engine.sh [psbbn-android checkout]   (default: /Volumes/SSD/Claude/psbbn-android)
set -euo pipefail
src=${1:-/Volumes/SSD/Claude/psbbn-android}/engine
dst=$(cd "$(dirname "$0")/.." && pwd)/app/src/main/cpp/psbbn/engine
mkdir -p "$dst"
rsync -a --delete --exclude '._*' --include '*/' --include '*.cpp' --include '*.h' --exclude '*' "$src/" "$dst/"
echo "engine synced: $(ls "$dst" | wc -l | tr -d ' ') files"
