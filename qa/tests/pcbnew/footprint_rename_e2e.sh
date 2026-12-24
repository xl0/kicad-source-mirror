#!/usr/bin/env bash
#
# Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/23345
#
# Renames footprints in the footprint editor and checks which files the library has afterwards. A footprint file may only
# go once the same footprint was saved under its new name, and neither the name of a board footprint nor a cancelled
# question may change the library.
#
# Runs on a virtual display of its own because it sends key presses and clicks.
#
# Usage: footprint_rename_e2e.sh /path/to/pcbnew /path/to/kicad-cli
#

set -u

PCBNEW="${1:-}"
KICAD_CLI="${2:-}"

if [ ! -x "$PCBNEW" ] || [ ! -x "$KICAD_CLI" ]; then
    echo "usage: $0 /path/to/pcbnew /path/to/kicad-cli" >&2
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
echo '{ "do_not_show_again": { "data_collection_prompt": true, "update_check_prompt": true } }' \
        > "$config/kicad_common.json"

# wait_window NAME: print the id of the visible window whose title matches NAME
wait_window()
{
    local i id

    for (( i = 0; i < 60; i++ )); do
        id=$( xdotool search --onlyvisible --name "$1" 2>/dev/null | tail -n 1 )

        if [ -n "$id" ]; then
            echo "$id"
            return
        fi

        sleep 1
    done
}

# start KEYS: open a project whose library holds NVMA and NVMB, and NVMB of its board in the footprint editor with KEYS
start()
{
    local name

    dir="$tmpdir/project"
    rm -rf "$dir"
    mkdir -p "$dir/fp.pretty"
    echo '{}' > "$dir/board.kicad_pro"
    echo '(fp_lib_table (version 7) (lib (name "fp") (type "KiCad") (uri "${KIPRJMOD}/fp.pretty") (options "") (descr "")))' \
            > "$dir/fp-lib-table"

    local body='(layer "F.Cu") (pad "1" smd rect (at 0 0) (size 5 5) (layers "F.Cu"))'

    for name in NVMA NVMB; do
        echo "(footprint \"$name\" (version 20241229) (generator \"pcbnew\") (descr \"made as $name\") $body)" \
                > "$dir/fp.pretty/$name.kicad_mod"
    done

    echo "(kicad_pcb (version 20241229) (generator \"pcbnew\") (paper \"A4\") (layers (0 \"F.Cu\" signal)" \
            "(2 \"B.Cu\" signal)) (net 0 \"\") (footprint \"fp:NVMB\" (at 100 100) $body))" > "$dir/board.kicad_pcb"

    "$PCBNEW" "$dir/board.kicad_pcb" > "$tmpdir/pcbnew.log" 2>&1 &
    editor=$!

    window=$( wait_window '^board.*PCB Editor' )
    [ -n "$window" ] || fail "the PCB editor did not open"
    sleep 5
    xdotool windowmove "$window" 0 0 windowsize "$window" 1280 960
    sleep 2
    xdotool mousemove 640 500 windowfocus "$window"
    sleep 1
    xdotool key ctrl+a
    sleep 1
    xdotool key "$1"

    window=$( wait_window 'Footprint Editor' )
    [ -n "$window" ] || fail "the footprint editor did not open"
    sleep 5
    xdotool windowmove "$window" 0 0 windowsize "$window" 1280 960
    sleep 2
    xdotool windowfocus "$window" mousemove 700 800 click 1   # an empty place of the canvas
    sleep 1
}

# tree_menu ROW ENTRY: click the entry at height ENTRY in the context menu of the footprint in ROW, NVMA being 0
tree_menu()
{
    local y=$(( 179 + $1 * 25 ))

    xdotool mousemove 80 $y click 1
    sleep 1
    xdotool mousemove 80 $y click 3
    sleep 2
    xdotool mousemove 180 $(( y + $2 )) click 1
}

# set_name NAME: type NAME in the properties dialog and press OK
set_name()
{
    window=$( wait_window '^Footprint Properties' )
    [ -n "$window" ] || fail "the properties dialog did not open"
    sleep 2
    eval "$( xdotool getwindowgeometry --shell "$window" )"   # sets X, Y, WIDTH and HEIGHT
    xdotool windowfocus "$window" mousemove $(( X + WIDTH * 2 / 5 )) $(( Y + HEIGHT - 219 )) click 1
    sleep 1
    xdotool key ctrl+a
    xdotool type "$1"
    sleep 1
    xdotool mousemove $(( X + WIDTH - 60 )) $(( Y + HEIGHT - 23 )) click 1
    sleep 3
}

save()
{
    window=$( wait_window 'Footprint Editor' )
    xdotool windowfocus "$window" mousemove 700 800
    sleep 1
    xdotool key ctrl+s
    sleep 4
}

# finish CASE EXPECTED: close the editor; the library must hold EXPECTED, a list of file:footprint it was made as
finish()
{
    local file held=

    kill -9 $editor
    wait $editor 2>/dev/null
    editor=

    for file in "$dir/fp.pretty"/*.kicad_mod; do
        held+=" $( basename "$file" .kicad_mod ):$( grep -o 'made as [A-Z]*' "$file" | cut -d' ' -f3 )"
    done

    if [ "$held" = " $2" ]; then
        echo "ok: $1"
    else
        echo "FAIL: $1: the library holds$held instead of $2" >&2
        failed=1
    fi
}

failed=0

start ctrl+e
xdotool mousemove 321 462 click 1   # show the library tree
sleep 2
tree_menu 1 243                     # the board footprint is the one of this name that is open
set_name NVMA
window=$( xdotool search --onlyvisible --name '^Confirmation' | tail -n 1 )
[ -z "$window" ] || { xdotool windowfocus "$window" key Return; sleep 2; }
save
finish "a board footprint gets the name of a library footprint" "NVMA:NVMA NVMB:NVMB"

start ctrl+shift+e
xdotool key e
set_name NVMA
window=$( wait_window '^Confirmation' )
[ -n "$window" ] || fail "no question before overwriting NVMA"
xdotool windowfocus "$window" key Escape
sleep 2
window=$( xdotool search --onlyvisible --name 'Footprint Properties' | tail -n 1 )
[ -z "$window" ] || { xdotool windowfocus "$window" key Escape; sleep 2; }
save
finish "overwriting is cancelled" "NVMA:NVMA NVMB:NVMB"

start ctrl+shift+e
tree_menu 0 243
set_name NVMX
finish "renamed in the properties from the library tree" "NVMB:NVMB NVMX:NVMA"

start ctrl+shift+e
xdotool mousemove 627 77 click --repeat 2 --delay 100 1       # keep the tab of NVMB
sleep 2
xdotool mousemove 80 179 click --repeat 2 --delay 100 1       # open NVMA
sleep 4
tree_menu 1 192
window=$( wait_window '^Change Footprint Name' )
[ -n "$window" ] || fail "the rename dialog did not open"
sleep 1
xdotool windowfocus "$window" key ctrl+a
xdotool type NVMX
sleep 1
xdotool key Return
sleep 4
finish "renamed while open in a background tab" "NVMA:NVMA NVMB:NVMB"

exit $failed
