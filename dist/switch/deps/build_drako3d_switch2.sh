#!/bin/bash
# Builds drako3d for the Switch 2 with Cemu-nx NAS's patch and installs it into $DEVKITPRO/libounce, where the drako3d
# core links it (cmake/switch/Deko3DDependencies.cmake checks for it).
#
# Why: drako3d keeps at most 256 free ranges per GPU virtual-address heap (source/ampere/dk_device.cpp,
# s_maxFreeRanges). Cemu's Drako3D renderer creates and frees memory blocks constantly, so the free list fills up within
# seconds of a game loading; an allocation that has to split a range then fails, drako3d raises a fatal error and the
# process ends ("The software was closed because an error occurred"). The patch raises the limit to 4096.
#
# Needs: devkitPro with devkitA64 and libounce (the [ounce] pacman repository), git, and drakotools
# (https://github.com/ouncebrew/drakotools: drakodef and drakomme) on PATH.
# Environment: DEVKITPRO (/opt/devkitpro), DRAKO3D_WORK (a folder whose path has no spaces; devkitPro's make
# splits paths at spaces), DRAKO3D_COMMIT (the pinned commit below).
set -euo pipefail

DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export DEVKITPRO
export PATH="${DEVKITPRO}/devkitA64/bin:${DEVKITPRO}/tools/bin:${PATH}"
# 0.5.1 (2026-11-30); its code is the same as 1b8b4bb, the last change to the sources.
DRAKO3D_COMMIT="${DRAKO3D_COMMIT:-7ee3311e7ae37d00ce0a40429d74455b90400a3a}"
DRAKO3D_WORK="${DRAKO3D_WORK:-${TMPDIR:-/tmp}/drako3d-nas}"
PATCH="$(cd "$(dirname "$0")" && pwd)/drako3d/drako3d-max-free-ranges.patch"
LIBOUNCE="${DEVKITPRO}/libounce"

# --if-needed: stop here when the installed library is already this script's build (the marker below matches it).
if [[ "${1:-}" == "--if-needed" && -f "${LIBOUNCE}/lib/libdrako3d.a" && -f "${LIBOUNCE}/lib/libdrako3d.a.cemu-nas" ]] &&
	[[ "$(sha256sum "${LIBOUNCE}/lib/libdrako3d.a" | cut -d' ' -f1)" == "$(head -n1 "${LIBOUNCE}/lib/libdrako3d.a.cemu-nas")" ]]; then
	echo "drako3d with the Cemu-nx NAS patch is already installed in ${LIBOUNCE}"
	exit 0
fi

case "${DRAKO3D_WORK}" in *" "*) echo "DRAKO3D_WORK must not contain spaces: ${DRAKO3D_WORK}" >&2; exit 1;; esac
for tool in drakodef drakomme git make aarch64-none-elf-gcc; do
	command -v "${tool}" > /dev/null || { echo "${tool} not found on PATH (see the comment at the top)" >&2; exit 1; }
done
[ -f "${LIBOUNCE}/switch2_rules" ] || { echo "libounce not found in ${LIBOUNCE}" >&2; exit 1; }

if [ ! -d "${DRAKO3D_WORK}/.git" ]; then
	rm -rf "${DRAKO3D_WORK}"
	git clone --quiet https://github.com/ouncebrew/drako3d.git "${DRAKO3D_WORK}"
fi
cd "${DRAKO3D_WORK}"
git fetch --quiet origin
git checkout --quiet --force "${DRAKO3D_COMMIT}"
git clean -fdxq
git apply "${PATCH}"
grep -q 's_maxFreeRanges = 4096;' source/ampere/dk_device.cpp

make --no-print-directory GPU_ARCH=ampere lib/libdrako3d.a

install -m 644 include/drako3d.h include/drako3d.hpp "${LIBOUNCE}/include/"
install -m 644 lib/libdrako3d.a "${LIBOUNCE}/lib/libdrako3d.a"
# The marker that Deko3DDependencies.cmake checks: the SHA-256 of the patched library.
sha256sum lib/libdrako3d.a | cut -d' ' -f1 > "${LIBOUNCE}/lib/libdrako3d.a.cemu-nas"
echo "drako3d ${DRAKO3D_COMMIT:0:7} with the Cemu-nx NAS patch installed in ${LIBOUNCE}"
