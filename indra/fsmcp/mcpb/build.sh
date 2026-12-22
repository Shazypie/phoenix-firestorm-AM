#!/bin/sh
# Packs the Claude extension into indra/fsmcp/dist/firestorm-viewer.mcpb. Needs Node.js.
set -e
cd "$(dirname "$0")"
staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT
cp -R manifest.json server ../../../LICENSE "$staging"
cp ../../newview/icons/release/firestorm_256.png "$staging/icon.png"
npx --yes @anthropic-ai/mcpb@2.1.2 validate "$staging/manifest.json"
mkdir -p ../dist
npx --yes @anthropic-ai/mcpb@2.1.2 pack "$staging" ../dist/firestorm-viewer.mcpb
