#!/usr/bin/env bash
# Build the Deluge desktop C-ABI bridge as either a true -m32 native smoke binary
# or a WebAssembly module (when Emscripten SDK >= 3.1.50 with C++23 libc++ is active).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
cd "${REPO_ROOT}"

MODE="${1:-m32}"

COMMON_INCLUDES=(
	-Idesktop
	-Idesktop/fatfs_posix
	-Idesktop/platform
	-Isrc
	-Isrc/deluge
	-Isrc/fatfs
	-Isrc/NE10/inc
	-Isrc/OSLikeStuff
	-Isrc/deluge/version
	-Ibuild/src/deluge
	-Ibuild/src/deluge/version
	-I"${SIMDE_DIR:-/tmp/simde}/simde"
	-Ibuild/_deps/argon-src/include
	-Ibuild/_deps/etl-src/include
)

if [[ "${MODE}" == "m32" ]]; then
	FLAGS=(
		-m32 -std=c++23 -stdlib=libstdc++ -fno-rtti -O1
		-Wno-ignored-attributes -Wno-implicit-const-int-float-conversion
		-fconstexpr-steps=10000000 -DUSE_TASK_MANAGER=1
		-include desktop/platform/desktop_compat.h
		"${COMMON_INCLUDES[@]}"
	)
	clang++-19 "${FLAGS[@]}" -c desktop/wasm/deluge_wasm.cpp -o /tmp/deluge_wasm_m32.o
	clang++-19 "${FLAGS[@]}" -c desktop/wasm/bridge_smoke.cpp -o /tmp/bridge_smoke_m32.o
	mapfile -t OBJS < <(ls /tmp/fw_obj_32/*.o | grep -v ui_test_main)
	clang++-19 -m32 -stdlib=libstdc++ -fno-rtti -Wl,--allow-multiple-definition \
		"${OBJS[@]}" /tmp/deluge_wasm_m32.o /tmp/bridge_smoke_m32.o -lm -o /tmp/deluge_bridge_m32
	echo "Built /tmp/deluge_bridge_m32"
	timeout 3 /tmp/deluge_bridge_m32
elif [[ "${MODE}" == "wasm" ]]; then
	if ! command -v em++ >/dev/null 2>&1; then
		echo "Error: em++ not found. Install Emscripten SDK (>= 3.1.50 for C++23 libc++) and source emsdk_env.sh." >&2
		exit 1
	fi
	echo "Emscripten detected: $(em++ --version | head -n 1)"
	EXPORTED_FUNCS='["_malloc","_free","_deluge_init","_deluge_step","_deluge_pad_action","_deluge_button_action","_deluge_select_encoder","_deluge_encoder","_deluge_mod_encoder","_deluge_render_pads","_deluge_mount_sd","_deluge_sd_exists","_deluge_render_audio","_deluge_get_audio_peak","_deluge_note_on","_deluge_note_off","_deluge_get_pads_rgb","_deluge_get_seven_seg_bytes","_deluge_get_seven_seg_text","_deluge_get_gold_knobs","_deluge_get_led_state","_deluge_get_menu_depth","_deluge_get_audio_sample_timer","_deluge_get_pad_updates","_deluge_get_seven_seg_updates","_deluge_get_gold_knob_updates","_deluge_get_led_updates"]'
	echo "Link flags: -O2 -fno-rtti -Wl,--allow-multiple-definition -sMODULARIZE=1 -sEXPORT_NAME=DelugeWasm -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=134217728 -sSTACK_SIZE=2097152 -sERROR_ON_UNDEFINED_SYMBOLS=0 -sEXPORTED_RUNTIME_METHODS='["FS","UTF8ToString","stringToNewUTF8","ccall","cwrap","HEAPU8","HEAPF32"]' -sEXPORTED_FUNCTIONS='${EXPORTED_FUNCS}'"
else
	echo "Usage: $0 [m32|wasm]" >&2
	exit 1
fi
