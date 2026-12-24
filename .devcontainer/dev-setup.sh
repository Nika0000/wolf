#!/bin/bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

# Bind-mounted/FetchContent dirs are owned by a different uid; avoid git "dubious ownership" errors.
git config --global --add safe.directory '*'

apt-get update

# Install development tools once when the container is created.
apt-get install -y gdb wayland-protocols libdrm-dev libsystemd-dev libncurses5-dev libncursesw5-dev

# Use a fresh build directory so setup can also be rerun after a partial failure.
nvtop_build_dir="$(mktemp -d /tmp/wolf-nvtop.XXXXXX)"
trap 'rm -rf -- "$nvtop_build_dir"' EXIT
git clone --depth 1 https://github.com/Syllo/nvtop.git "$nvtop_build_dir/source"
CXX=/usr/bin/clang++ cmake -S "$nvtop_build_dir/source" -B "$nvtop_build_dir/build" \
  -DNVIDIA_SUPPORT=ON -DAMDGPU_SUPPORT=ON -DINTEL_SUPPORT=ON
cmake --build "$nvtop_build_dir/build" --target install --config Release
