#!/bin/bash
# Builds, tests and packs the Linux program in a Rocky Linux 8 container.
#   installers/linux/build.sh
# Result: build/installer/HighFrequencyView-<version>-linux-x86_64.tar.gz, with an install.sh that
# installs for the current user (no administrator rights).
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION=$(sed -n 's/^project(HighFrequencyViewer VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
if [ -n "${CONTAINER_RUNTIME:-}" ]; then
  CTR="$CONTAINER_RUNTIME"
elif command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
  CTR=docker
elif command -v podman >/dev/null 2>&1; then
  CTR=podman
else
  echo "Need Docker or Podman to build the Linux package." >&2
  exit 1
fi
"$CTR" build -q -t hfv-build installers/linux
mkdir -p build/installer
CHOWN_CMD=""
if [ "$CTR" != "podman" ] || [ "$(id -u)" -eq 0 ]; then
  CHOWN_CMD="chown $(id -u):$(id -g) \"/out/\$N.tar.gz\""
fi
"$CTR" run --rm -v "$PWD":/src:ro -v "$PWD/build/installer":/out hfv-build bash -euc '
  cp -r /src /work && rm -rf /work/build && cd /work
  cmake -S . -B build -DHF_STATIC_LIBSTDCPP=ON > /dev/null && cmake --build build -j "$(nproc)" | grep -E "warning|error|hfview$" || true
  HF_REQUIRE_BUILD=1 python3.11 -m pytest tests -q -p no:cacheprovider
  N=HighFrequencyView-'"$VERSION"'-linux-x86_64
  mkdir -p "/tmp/$N" && cd "/tmp/$N"
  install -s /work/build/linux/viewer/high-frequency-view .
  cp /work/linux/viewer/high-frequency-view.desktop /work/installers/linux/install.sh .
  chmod 755 install.sh
  tar czf "/out/$N.tar.gz" -C /tmp "$N"
  '"$CHOWN_CMD"''
echo "build/installer/HighFrequencyView-$VERSION-linux-x86_64.tar.gz"
