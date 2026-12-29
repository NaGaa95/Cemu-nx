#!/usr/bin/env bash
set -euo pipefail

export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD_JOBS="${BUILD_JOBS:-$(nproc)}"
SWITCH_BUILD_DIR="${SWITCH_BUILD_DIR:-build_switch}"
CEMU_SWITCH_DEKO3D_RUNTIME="${CEMU_SWITCH_DEKO3D_RUNTIME:-OFF}"
CEMU_RUNTIME_OUTPUT_DIR="${CEMU_RUNTIME_OUTPUT_DIR:-${ROOT}/bin}"
RELEASE_VERSION="${RELEASE_VERSION:-1.3.7}"
case "${BUILD_JOBS}" in
	''|*[!0-9]*|0) echo "BUILD_JOBS must be a positive integer" >&2; exit 2 ;;
esac
if [[ ! "$RELEASE_VERSION" =~ ^([0-9]+)\.([0-9]+)\.([0-9]+)$ ]]; then
	echo "RELEASE_VERSION must use major.minor.patch format" >&2
	exit 2
fi
VERSION_MAJOR="${BASH_REMATCH[1]}"
VERSION_MINOR="${BASH_REMATCH[2]}"
VERSION_PATCH="${BASH_REMATCH[3]}"
cd "${ROOT}"

bash "${ROOT}/dist/switch/deps/prepare_submodules.sh"

if [[ "$CEMU_SWITCH_DEKO3D_RUNTIME" == ON ]]; then
	# mesa-nx's newest deko3d goes over devkitPro's
	DEKO3D_SDK_ZIP="$(printf '%s\n' "${ROOT}"/../mesa-nx/dist/deko3d-*-switch-horizon-sdk.zip | sort -V | tail -n 1)"
	if [[ -f "${DEKO3D_SDK_ZIP}" ]] &&
		! bsdtar -xOf "${DEKO3D_SDK_ZIP}" opt/devkitpro/libnx/deko3d.sha256 | (cd "${DEVKITPRO}" && sha256sum --check --status 2>/dev/null); then
		echo ">> Installing ${DEKO3D_SDK_ZIP##*/}"
		bsdtar -xmf "${DEKO3D_SDK_ZIP}" -C "${DEVKITPRO}" --strip-components 2
	fi
else
	# mesa-nx's newest SDK, unless SWITCH_MESA_SDK_ROOT names an extracted one
	if [[ -z "${SWITCH_MESA_SDK_ROOT:-}" ]]; then
		MESA_SDK_ZIP="${CEMU_SWITCH_MESA_SDK_ZIP:-$(printf '%s\n' "${ROOT}"/../mesa-nx/dist/mesa-*-switch-unified-horizon-sdk.zip | sort -V | tail -n 1)}"
		MESA_SDK_ZIP="$(realpath -e "${MESA_SDK_ZIP}")"
		MESA_VERSION="${MESA_SDK_ZIP##*/mesa-}"
		MESA_SDK_DIR="${ROOT}/dependencies/switch_mesa_sdk_${MESA_VERSION%%-*}"
		MESA_SDK_SHA256="$(sha256sum < "${MESA_SDK_ZIP}")"
		if [[ "$(cat "${MESA_SDK_DIR}/.sha256" 2>/dev/null)" != "${MESA_SDK_SHA256}" ]]; then
			rm -rf "${MESA_SDK_DIR}"
			mkdir -p "${MESA_SDK_DIR}"
			(cd "${MESA_SDK_DIR}" && cmake -E tar xf "${MESA_SDK_ZIP}" --touch)
			echo "${MESA_SDK_SHA256}" > "${MESA_SDK_DIR}/.sha256"
		fi
		SWITCH_MESA_SDK_ROOT="${MESA_SDK_DIR}/opt/devkitpro/portlibs/switch"
	fi
	if [[ ! -f "${SWITCH_MESA_SDK_ROOT}/lib/libvulkan.a" ]]; then
		echo "No Mesa SDK in ${SWITCH_MESA_SDK_ROOT}" >&2
		exit 2
	fi
	export SWITCH_MESA_SDK_ROOT
	echo ">> Mesa SDK: ${SWITCH_MESA_SDK_ROOT}"

	# Rebuild when the Mesa SDK changes to avoid mixing driver objects.
	CACHED_MESA_SDK_ROOT=""
	if [[ -f "${SWITCH_BUILD_DIR}/CMakeCache.txt" ]]; then
		CACHED_MESA_SDK_ROOT="$(sed -n 's/^SWITCH_MESA_SDK_ROOT:[^=]*=//p' \
			"${SWITCH_BUILD_DIR}/CMakeCache.txt" | head -1)"
	fi
	if [[ -n "${CACHED_MESA_SDK_ROOT}" && "${CACHED_MESA_SDK_ROOT}" != "${SWITCH_MESA_SDK_ROOT}" ]]; then
		echo ">> Mesa SDK changed from ${CACHED_MESA_SDK_ROOT}; rebuilding from scratch"
		rm -rf "${SWITCH_BUILD_DIR}"
	fi

	echo ">> Localizing NVK driver symbols ..."
	bash "${ROOT}/dist/switch/deps/prepare_nvk.sh"
fi

cmake -S . -B "${SWITCH_BUILD_DIR}" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="${ROOT}/cmake/Toolchain-Switch.cmake" \
	-DCMAKE_BUILD_TYPE=Release \
	-DCEMU_SWITCH_DEKO3D_RUNTIME="${CEMU_SWITCH_DEKO3D_RUNTIME}" \
	-DCEMU_RUNTIME_OUTPUT_DIR="${CEMU_RUNTIME_OUTPUT_DIR}" \
	-DEMULATOR_VERSION_MAJOR="${VERSION_MAJOR}" \
	-DEMULATOR_VERSION_MINOR="${VERSION_MINOR}" \
	-DEMULATOR_VERSION_PATCH="${VERSION_PATCH}" \
	-DENABLE_OPENGL=ON \
	-DENABLE_VULKAN=ON \
	-DSWITCH_MESA_SDK_ROOT="${SWITCH_MESA_SDK_ROOT:-}" \
	-DSWITCH_LTO_JOBS="${BUILD_JOBS}"

cmake --build "${SWITCH_BUILD_DIR}" --parallel "${BUILD_JOBS}" --target CemuNro

echo ">> Output: ${CEMU_RUNTIME_OUTPUT_DIR}/cemu_core.nro"
