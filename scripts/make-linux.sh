#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-$(uname -m)}" in
    arm64 | aarch64) arch=arm64 ;;
    amd64 | x86_64) arch=amd64 ;;
    *) echo "Use arm64 or x86_64." >&2; exit 2 ;;
esac
mkdir -p dist/linux
docker build --platform "linux/$arch" -t "infinitzoom-linux:$arch" packaging/linux
docker run --rm --platform "linux/$arch" -v "$PWD:/src:ro" -v "$PWD/dist/linux:/out" -v "infinitzoom-blood-$arch:/root/.cache/blood" \
    "infinitzoom-linux:$arch" bash /src/packaging/linux/build.sh
