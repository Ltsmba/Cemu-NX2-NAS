#!/usr/bin/env bash
# Cemu-NX2 NAS: prepare the public OunceVK driver (devkitPro package ouncevk) for the Switch 2 Vulkan core, for builds
# without the private Switch 2 Mesa SDK. Output: dependencies/ouncevk_local/libouncevk_local.o (ignored by Git).
#
# Cemu's Vulkan renderer defines the public vk* names itself, as dispatch-table function pointers (the
# VK_NO_PROTOTYPES loader pattern, started from vk_icdGetInstanceProcAddr). So OunceVK's archive is merged into one
# relocatable object and its public ^vk[A-Z] entry points are made local; the ICD entry points (vk_icd*, with an
# underscore after "vk") stay global. The same recipe as dist/switch/localize_nvk.sh for the Switch 1 SDK.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
BIN="${DEVKITPRO}/devkitA64/bin"
LD="${BIN}/aarch64-none-elf-ld"
OBJCOPY="${BIN}/aarch64-none-elf-objcopy"
NM="${BIN}/aarch64-none-elf-nm"

SRC="${DEVKITPRO}/portlibs/switch2/lib/libouncevk.a"
OUT_DIR="${ROOT}/dependencies/ouncevk_local"
MERGED="${OUT_DIR}/ouncevk_merged.o"
LOCAL="${OUT_DIR}/libouncevk_local.o"
SYMS="${OUT_DIR}/public_vk_symbols.txt"
STAMP="${OUT_DIR}/source.sha256"

if [[ ! -f "${SRC}" ]]; then
	echo "OunceVK not found: ${SRC} (install the devkitPro package ouncevk from ounce-devkit)" >&2
	exit 1
fi
mkdir -p "${OUT_DIR}"

# Reused while OunceVK and this script are unchanged (a new object relinks the core).
STAMP_VALUE="$(sha256sum "${SRC}" "${BASH_SOURCE[0]}" | awk '{ print $1 }' | tr '\n' ' ')"
if [[ -f "${LOCAL}" && -f "${STAMP}" && "$(cat "${STAMP}")" == "${STAMP_VALUE}" ]]; then
	echo "OunceVK is already prepared: ${LOCAL#${ROOT}/}"
	exit 0
fi

echo "Merging ${SRC} into one object (ICD entry points kept) ..."
"${LD}" -r \
	-u vk_icdGetInstanceProcAddr \
	-u vk_icdNegotiateLoaderICDInterfaceVersion \
	-u vk_icdGetPhysicalDeviceProcAddr \
	--whole-archive "${SRC}" --no-whole-archive \
	-o "${MERGED}"

"${NM}" -g --defined-only "${MERGED}" | awk '$NF ~ /^vk[A-Z]/ { print $NF }' | LC_ALL=C sort -u > "${SYMS}"
if [[ ! -s "${SYMS}" ]]; then
	echo "OunceVK has no public Vulkan entry points to localize" >&2
	exit 1
fi
echo "Localizing $(wc -l < "${SYMS}") public vk* entry points ..."
"${OBJCOPY}" --localize-symbols="${SYMS}" "${MERGED}" "${LOCAL}"
rm -f "${MERGED}"

if "${NM}" -g --defined-only "${LOCAL}" | awk '$NF ~ /^vk[A-Z]/ { found = 1 } END { exit !found }'; then
	echo "The localized OunceVK object still exports a public Vulkan entry point" >&2
	exit 1
fi
for symbol in vk_icdGetInstanceProcAddr vk_icdNegotiateLoaderICDInterfaceVersion vk_icdGetPhysicalDeviceProcAddr; do
	if ! "${NM}" -g --defined-only "${LOCAL}" | awk -v expected="${symbol}" '$NF == expected { found = 1 } END { exit !found }'; then
		echo "The localized OunceVK object does not export ${symbol}" >&2
		exit 1
	fi
done
printf '%s' "${STAMP_VALUE}" > "${STAMP}"
echo "Prepared OunceVK: ${LOCAL#${ROOT}/}"
