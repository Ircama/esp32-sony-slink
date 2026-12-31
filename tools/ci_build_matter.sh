#!/usr/bin/env bash
# The Matter build in CI (.github/workflows/firmware.yml), inside the espressif/idf:v6.1 image: installs esp-matter, then runs tools/build_matter.sh.
# By hand, use tools/build_matter.sh in your own shell (docs/MATTER.md).
set -eo pipefail
P="$(cd "$(dirname "$0")/.." && pwd)"

apt-get update
apt-get install -y --no-install-recommends git gcc g++ pkg-config libssl-dev libdbus-1-dev libglib2.0-dev libavahi-client-dev ninja-build \
    python3-venv python3-dev python3-pip unzip libgirepository1.0-dev libcairo2-dev libreadline-dev

. "$IDF_PATH/export.sh"
export ESP_MATTER_PATH=/opt/esp-matter
git clone --depth 1 --branch release/v1.6.1 https://github.com/espressif/esp-matter.git "$ESP_MATTER_PATH"
cd "$ESP_MATTER_PATH"
git submodule update --init --depth 1
(cd connectedhomeip/connectedhomeip && ./scripts/checkout_submodules.py --shallow --platform esp32 linux)
./install.sh --no-host-tool
. ./export.sh

git config --global --add safe.directory "$P"
cd "$P"
rm -rf build sdkconfig dependencies.lock managed_components
bash tools/build_matter.sh
