#!/usr/bin/env bash
#
# Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23108
#
# Grabs items and mirrors or rotates them before placing them, without moving the mouse.
# They must turn about the cursor, or about their own anchor.
#
# Usage: mirror_moved_items_e2e.sh /path/to/eeschema /path/to/kicad-cli
#

set -u

EESCHEMA="${1:-}"
KICAD_CLI="${2:-}"

if [ ! -x "$EESCHEMA" ] || [ ! -x "$KICAD_CLI" ]; then
    echo "usage: $0 /path/to/eeschema /path/to/kicad-cli" >&2
    exit 2
fi

if [ -z "${KICAD_QA_IN_XVFB:-}" ]; then
    if ! command -v xvfb-run >/dev/null 2>&1 || ! command -v xdotool >/dev/null 2>&1; then
        echo "SKIP: xvfb-run or xdotool not available" >&2
        exit 77
    fi

    KICAD_QA_IN_XVFB=1 exec xvfb-run -a "--server-args=-screen 0 1280x960x24" "$0" "$@"
fi

tmpdir=$( mktemp -d )
editor=
failed=0

cleanup()
{
    kill -9 $editor 2>/dev/null
    wait 2>/dev/null
    rm -rf "$tmpdir"
}

trap cleanup EXIT

# X11 is what xdotool can drive.
export GDK_BACKEND=x11
export LC_ALL=C.UTF-8
export KICAD_CONFIG_HOME="$tmpdir/config"

# The contents of the sheet
echo '(kicad_sch (version 20250114) (generator "eeschema") (generator_version "9.0")
      (uuid "23108000-0000-4000-8000-000000000008") (paper "A4") (lib_symbols))' > "$tmpdir/sub.kicad_sch"

# Valid settings and library tables keep the setup wizard away.
config="$KICAD_CONFIG_HOME/$( "$KICAD_CLI" version | cut -d. -f1,2 )"
mkdir -p "$config"
echo '(sym_lib_table (version 7))' > "$config/sym-lib-table"
echo '(fp_lib_table (version 7))' > "$config/fp-lib-table"
echo '(design_block_lib_table (version 7))' > "$config/design-block-lib-table"
echo '{ "do_not_show_again": { "data_collection_prompt": true, "update_check_prompt": true },
        "input": { "warp_mouse_on_move": false } }' > "$config/kicad_common.json"

# check NAME "X Y" ITEM MIN MAX KEY..: press the KEYs with the mouse at X Y.  The x coordinate of ITEM
# must then be between MIN and MAX.
check()
{
    local name="$1" mouse="$2" item="$3" min="$4" max="$5"
    local sch="$tmpdir/$name.kicad_sch"
    local window= i k x

    shift 5

    echo '{}' > "$tmpdir/$name.kicad_pro"

    cat > "$sch" <<'EOF'
(kicad_sch
	(version 20250114)
	(generator "eeschema")
	(generator_version "9.0")
	(uuid "23108000-0000-4000-8000-000000000001")
	(paper "A4")
	(lib_symbols)
	(label "LEFT" (at 101.6 101.6 0) (effects (font (size 1.27 1.27)) (justify left bottom))
		(uuid "23108000-0000-4000-8000-000000000002"))
	(label "RIGHT" (at 127 101.6 0) (effects (font (size 1.27 1.27)) (justify left bottom))
		(uuid "23108000-0000-4000-8000-000000000003"))
	(no_connect (at 127 114.3) (uuid "23108000-0000-4000-8000-000000000004"))
	(sheet (at 101.6 109.22) (size 12.7 7.62) (stroke (width 0) (type solid)) (fill (color 0 0 0 0))
		(uuid "23108000-0000-4000-8000-000000000005")
		(property "Sheetname" "S" (at 101.6 108.5 0) (effects (font (size 1.27 1.27))))
		(property "Sheetfile" "sub.kicad_sch" (at 101.6 118 0) (effects (font (size 1.27 1.27))))
		(pin "PIN" input (at 114.3 111.76 0) (effects (font (size 1.27 1.27)))
			(uuid "23108000-0000-4000-8000-000000000006")))
	(wire (pts (xy 114.3 111.76) (xy 121.92 111.76)) (stroke (width 0) (type default))
		(uuid "23108000-0000-4000-8000-000000000007"))
)
EOF

    "$EESCHEMA" "$sch" > "$tmpdir/$name.log" 2>&1 &
    editor=$!

    for (( i = 0; i < 60; i++ )); do
        window=$( xdotool search --onlyvisible --name "^$name.*Schematic Editor" 2>/dev/null | tail -n 1 )
        [ -n "$window" ] && break
        sleep 1
    done

    sleep 5
    xdotool windowmove "$window" 0 0 windowsize "$window" 1280 960
    sleep 2
    xdotool mousemove 800 500 windowfocus "$window"
    sleep 1

    xdotool key ctrl+Home   # zoom to objects
    sleep 1

    # Give the canvas the keyboard
    xdotool mousemove 900 400 click 1
    sleep 1

    if [ "$name" = labels ]; then
        # Select both with a box.  The other items are picked up from under the mouse.
        xdotool mousemove 1230 390
        sleep 1
        xdotool mousedown 1

        for x in 1000 800 600 400; do
            xdotool mousemove $x 200
            sleep 0.2
        done

        sleep 1
        xdotool mouseup 1
        sleep 1
    fi

    xdotool mousemove $mouse
    sleep 1

    for k in "$@" Return ctrl+s; do
        xdotool key $k
        sleep 1
    done

    for (( i = 0; i < 20; i++ )); do
        grep -q 'version 20250114' "$sch" || break
        sleep 0.5
    done

    kill -9 $editor
    wait $editor 2>/dev/null
    editor=

    x=$( tr -d '\n\t' < "$sch" | sed -n "s/.*$item *(at \([0-9.]*\) .*/\1/p" )

    if awk "BEGIN { exit !( $x > $min && $x < $max ) }"; then
        echo "OK: $name: x = $x"
    else
        echo "FAIL: $name: x = $x, not between $min and $max" >&2
        cat "$tmpdir/$name.log" >&2
        failed=1
    fi
}

# Held by the right one, the left label changes sides
check labels "1110 300" '"LEFT"' 147 157 g x

# Held in the middle of the lower edge, the pin changes sides
check sheet "658 658" '"PIN" input' 101 102 m g x

# Held beside its anchor and moved by one grid step
check no_connect "1112 582" no_connect 128.2 128.3 m Right r

exit $failed
