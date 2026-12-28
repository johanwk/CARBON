#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")/.."
CC=${CC:-cc}
UBSAN_OPTIONS=halt_on_error=1
export UBSAN_OPTIONS
case $(uname -s) in
    Darwin) LINK_GC=-Wl,-dead_strip ;;
    *) LINK_GC=-Wl,--gc-sections ;;
esac
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

"$CC" -Isrc -x c -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/virtual_cv_test.c.in -o "$TMP/virtual-cv"
"$TMP/virtual-cv" > "$TMP/cv-frame"
PYTHONPATH=tools python3 -B -c 'from virtual_cv import decode; import sys
b=sys.stdin.buffer.read()
assert decode(b)==(0,0,5,0,127,2048,4095)
assert decode(b[:-1]) is None and decode(b[:11]+bytes([16])+b[12:]) is None' < "$TMP/cv-frame"
echo 'Virtual CV framing and receiver tests passed'
"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    tests/conditional_test.c.in -o "$TMP/conditional"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/voicing_test.c.in -o "$TMP/voicing"
"$TMP/voicing"
"$TMP/conditional"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/chord_name_test.c.in src/seq/chord_name.c -o "$TMP/chord-name"
"$TMP/chord-name"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/engine_test.c.in src/midi/midi_utils.c src/util/seq_utils.c \
    src/seq/midi_ctrl.c "$LINK_GC" -o "$TMP/engine"
"$TMP/engine"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-deprecated-declarations \
    tests/editor_test.c.in src/midi/midi_utils.c src/util/seq_utils.c \
    src/util/panel_utils.c src/seq/midi_ctrl.c src/seq/arp_progs.c src/seq/scale.c "$LINK_GC" -o "$TMP/editor"
"$TMP/editor"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/song_test.c.in src/util/seq_utils.c "$LINK_GC" -o "$TMP/song"
"$TMP/song"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/sanitize_test.c.in src/util/seq_utils.c "$LINK_GC" -o "$TMP/sanitize"
"$TMP/sanitize"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-deprecated-declarations tests/root_test.c.in src/seq/scale.c src/midi/midi_utils.c \
    src/util/seq_utils.c "$LINK_GC" -o "$TMP/root"
"$TMP/root"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/pitch_integration_test.c.in src/seq/scale.c src/midi/midi_utils.c \
    src/util/seq_utils.c src/seq/midi_ctrl.c "$LINK_GC" -o "$TMP/pitch-integration"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/humanize_test.c.in src/seq/scale.c src/midi/midi_utils.c \
    src/util/seq_utils.c src/seq/midi_ctrl.c "$LINK_GC" -o "$TMP/humanize"
"$TMP/humanize"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/remote_harmony_test.c.in src/seq/scale.c src/midi/midi_utils.c \
    src/util/seq_utils.c src/seq/midi_ctrl.c "$LINK_GC" -o "$TMP/remote-harmony"
"$TMP/remote-harmony"
"$TMP/pitch-integration"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections tests/song_layout_test.c.in \
    "$LINK_GC" -o "$TMP/song-layout"
"$TMP/song-layout"

# Cross-language host-tool offsets must also match the production song layout.
"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections tests/exchange_layout.c.in \
    "$LINK_GC" -o "$TMP/exchange-layout"
"$TMP/exchange-layout"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
    -Wno-tautological-constant-out-of-range-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/root_ui_test.c.in src/seq/scale.c src/seq/chord_name.c src/util/panel_utils.c src/util/seq_utils.c \
    "$LINK_GC" -o "$TMP/root-ui"
"$TMP/root-ui"

# Apple clang predefines __weak for Objective-C, not ELF-style callbacks.
"$CC" -U__weak '-D__weak=__attribute__((weak))' \
    -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/clock_test.c.in src/midi/midi_clock.c src/midi/midi_utils.c \
    src/util/seq_utils.c src/seq/midi_ctrl.c "$LINK_GC" -o "$TMP/clock"
"$TMP/clock"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-tautological-constant-out-of-range-compare \
    tests/gui_status_test.c.in src/util/panel_utils.c src/util/seq_utils.c src/seq/scale.c \
    src/seq/chord_name.c "$LINK_GC" -o "$TMP/gui-status"
"$TMP/gui-status"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -IDrivers/STM32F4xx_HAL_Driver/Inc -fsanitize=address,undefined \
    tests/sysex_test.c.in -o "$TMP/sysex"
"$TMP/sysex"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/ext_flash_test.c.in "$LINK_GC" -o "$TMP/ext-flash"
"$TMP/ext-flash"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/glide_cv_test.c.in src/midi/midi_utils.c "$LINK_GC" -o "$TMP/glide-cv"
"$TMP/glide-cv"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/root_out_test.c.in src/midi/midi_utils.c "$LINK_GC" -o "$TMP/root-out"
"$TMP/root-out"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-cpp \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/straight_ctrl_test.c.in src/util/seq_utils.c "$LINK_GC" -o "$TMP/straight-ctrl"
"$TMP/straight-ctrl"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    tests/snapshot_keys_test.c.in -o "$TMP/snapshot-keys"
"$TMP/snapshot-keys"

"$CC" -x c -std=c11 -Wall -Wextra -Werror \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-deprecated-declarations tests/scene_mask_panel_test.c.in "$LINK_GC" -o "$TMP/scene-mask-panel"
"$TMP/scene-mask-panel"

"$CC" -x c -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -Wno-unused-parameter -Wno-sign-compare \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/undo_ctrl_test.c.in src/util/seq_utils.c "$LINK_GC" -o "$TMP/undo-ctrl"
"$TMP/undo-ctrl"

# Screenshot renderer smoke test: production gfx/GUI into host framebuffer.
sh tools/screenshots/render.sh "$TMP/screens" both >/dev/null
for lcd in lcda lcdb; do
    set -- "$TMP/screens/"*"-$lcd.png"
    if [ "$#" -ne 37 ]; then
        echo "Expected 37 screenshots for $lcd, got $#" >&2
        exit 1
    fi
done
echo "screenshot renderer passed"
