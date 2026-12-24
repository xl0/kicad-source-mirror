#!/usr/bin/env bash
#
# Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26357
#
# Moves a group by a wire end and mirrors or rotates it before placing it, without moving the mouse.
# The wire end must stay where it is, as it is the point under the cursor.
#
# When the cursor does not warp to an anchor there is no such point.  The group then turns around the half grid
# position nearest to its centre, which keeps the wires on the grid.
#
# Runs on a virtual display of its own because it sends key presses.
#
# Usage: mirror_moved_group_e2e.sh /path/to/eeschema /path/to/kicad-cli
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

cleanup()
{
    kill -9 $editor 2>/dev/null
    wait 2>/dev/null
    rm -rf "$tmpdir"
}

trap cleanup EXIT

fail()
{
    echo "FAIL: $1" >&2
    cat "$tmpdir"/*.log >&2
    exit 1
}

# X11 is what xdotool can drive.
export GDK_BACKEND=x11
export LC_ALL=C.UTF-8
export KICAD_CONFIG_HOME="$tmpdir/config"

# Valid settings and library tables keep the setup wizard away.
version=$( "$KICAD_CLI" version | cut -d. -f1,2 )
config="$KICAD_CONFIG_HOME/$version"
mkdir -p "$config"
echo '(sym_lib_table (version 7))' > "$config/sym-lib-table"
echo '(fp_lib_table (version 7))' > "$config/fp-lib-table"
echo '(design_block_lib_table (version 7))' > "$config/design-block-lib-table"

# check WARP KEYS WIRE: press KEYS during the move, with the preference to warp the cursor set to WARP;
# the horizontal wire must then have the ends WIRE.
check()
{
    local warp="$1" keys="$2" expected="$3"
    local name="group_${warp}_${keys// /_}"
    local sch="$tmpdir/$name.kicad_sch"
    local window= i x k

    echo '{ "do_not_show_again": { "data_collection_prompt": true, "update_check_prompt": true },
            "input": { "warp_mouse_on_move": '$warp' } }' > "$config/kicad_common.json"
    echo '{}' > "$tmpdir/$name.kicad_pro"

    # The label makes the centre of the group lie off the grid.
    cat > "$sch" <<'EOF'
(kicad_sch
	(version 20250114)
	(generator "eeschema")
	(generator_version "9.0")
	(uuid "26357000-0000-4000-8000-000000000001")
	(paper "A4")
	(lib_symbols)
	(wire (pts (xy 101.6 101.6) (xy 127 101.6)) (stroke (width 0) (type default))
		(uuid "26357000-0000-4000-8000-000000000002"))
	(wire (pts (xy 101.6 88.9) (xy 101.6 101.6)) (stroke (width 0) (type default))
		(uuid "26357000-0000-4000-8000-000000000003"))
	(global_label "HELPER" (shape input) (at 101.6 88.9 180)
		(effects (font (size 1.27 1.27)) (justify right))
		(uuid "26357000-0000-4000-8000-000000000004"))
	(group "" (uuid "26357000-0000-4000-8000-000000000005")
		(members "26357000-0000-4000-8000-000000000002" "26357000-0000-4000-8000-000000000003"
			"26357000-0000-4000-8000-000000000004"))
	(sheet_instances (path "/" (page "1")))
)
EOF

    "$EESCHEMA" "$sch" > "$tmpdir/$name.log" 2>&1 &
    editor=$!

    for (( i = 0; i < 60; i++ )); do
        window=$( xdotool search --onlyvisible --name "^$name.*Schematic Editor" 2>/dev/null | tail -n 1 )
        [ -n "$window" ] && break
        sleep 1
    done

    [ -n "$window" ] || fail "the schematic editor did not open"

    sleep 5
    xdotool windowmove "$window" 0 0 windowsize "$window" 1280 960
    sleep 2
    xdotool mousemove 800 500 windowfocus "$window"
    sleep 1
    xdotool key ctrl+Home   # zoom to objects
    sleep 1

    # Select the group with a box, dragged to the left so that it needs only to touch it.
    xdotool mousemove 1100 850 mousedown 1

    for x in 1000 900 800 700 600 500; do
        xdotool mousemove $x $(( x - 300 ))
        sleep 0.1
    done

    xdotool mouseup 1
    sleep 1

    # Close enough to the right end of the horizontal wire to be held by it: https://gitlab.com/kicad/code/kicad/-/issues/22458
    xdotool mousemove 1200 650
    sleep 1

    for k in m $keys Return ctrl+s; do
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

    # The horizontal wire is the one which ends in the point of the move.
    tr -d '\n\t' < "$sch" | grep -qF "(pts$expected)" \
        || fail "warp $warp, $keys: no wire $expected in $( tr -d '\n\t' < "$sch" | grep -oE '\(pts[^p]*' | tr '\n' ' ' )"
}

check true x "(xy 152.4 101.6) (xy 127 101.6)"
check true y "(xy 101.6 101.6) (xy 127 101.6)"
check true r "(xy 127 127) (xy 127 101.6)"

check false x "(xy 116.84 101.6) (xy 91.44 101.6)"
check false y "(xy 101.6 87.63) (xy 127 87.63)"
check false r "(xy 116.205 102.235) (xy 116.205 76.835)"

echo "OK: the point by which a group is moved stays in place, and without one the group stays on the grid."
