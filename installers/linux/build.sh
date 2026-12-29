#!/bin/bash
# Builds, tests and packs the Linux program in a Rocky Linux 9 container.
#   installers/linux/build.sh
# Result: build/installer/HighFrequencyView-<version>-linux-x86_64.tar.gz, with an install.sh that
# installs for the current user (no administrator rights).
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION=$(sed -n 's/^project(HighFrequencyViewer VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
docker build -q -t hfv-build installers/linux
mkdir -p build/installer
docker run --rm -v "$PWD":/src:ro -v "$PWD/build/installer":/out hfv-build bash -euc '
  cp -r /src /work && rm -rf /work/build && cd /work
  cmake -S . -B build > /dev/null && cmake --build build -j "$(nproc)" | grep -E "warning|error|hfview$" || true
  HF_REQUIRE_BUILD=1 python3 -m pytest tests -q -p no:cacheprovider
  N=HighFrequencyView-'"$VERSION"'-linux-x86_64
  mkdir -p "/tmp/$N" && cd "/tmp/$N"
  install -s /work/build/linux/viewer/high-frequency-view .
  cp /work/linux/viewer/high-frequency-view.desktop /work/installers/linux/install.sh .
  chmod 755 install.sh
  tar czf "/out/$N.tar.gz" -C /tmp "$N"
  chown '"$(id -u):$(id -g)"' "/out/$N.tar.gz"'
echo "build/installer/HighFrequencyView-$VERSION-linux-x86_64.tar.gz"
