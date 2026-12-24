#!/usr/bin/env bash
#
# Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23345
#
# Renames a footprint in the Footprint Properties dialog of the footprint editor to a name with outer whitespace.
# The footprint must be saved without it, as no symbol can reference such a name.
#
# A footprint which already has such a name must keep it when only other properties are edited.
#
# Runs on a virtual display of its own because it sends key presses.
#
# Usage: footprint_name_whitespace_e2e.sh /path/to/pcbnew /path/to/kicad-cli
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

# check OLD TYPED EXPECTED: edit the properties of the library footprint OLD, with the name TYPED unless that is empty;
# the library must then hold only the edited footprint EXPECTED.
check()
{
    local old="$1" typed="$2" expected="$3"
    local dir="$tmpdir/project"
    local window i

    rm -rf "$dir"
    mkdir -p "$dir/fp.pretty"
    echo '{}' > "$dir/board.kicad_pro"
    echo '(fp_lib_table (version 7) (lib (name "fp") (type "KiCad") (uri "${KIPRJMOD}/fp.pretty") (options "") (descr "")))' \
            > "$dir/fp-lib-table"

    local body='(layer "F.Cu") (pad "1" smd rect (at 0 0) (size 5 5) (layers "F.Cu"))'

    echo "(footprint \"$old\" (version 20241229) (generator \"pcbnew\") $body)" > "$dir/fp.pretty/$old.kicad_mod"
    echo "(kicad_pcb (version 20241229) (generator \"pcbnew\") (paper \"A4\") (layers (0 \"F.Cu\" signal)" \
            "(2 \"B.Cu\" signal)) (net 0 \"\") (footprint \"fp:$old\" (at 100 100) $body))" > "$dir/board.kicad_pcb"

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
    xdotool key ctrl+shift+e

    window=$( wait_window 'Footprint Editor' )
    [ -n "$window" ] || fail "the footprint editor did not open"
    sleep 5
    xdotool windowmove "$window" 0 0 windowsize "$window" 1280 960
    sleep 2
    xdotool windowfocus "$window" mousemove 700 800 click 1   # an empty place of the canvas
    sleep 1
    xdotool key e

    window=$( wait_window '^Footprint Properties' )
    [ -n "$window" ] || fail "the properties dialog did not open"
    sleep 2
    eval "$( xdotool getwindowgeometry --shell "$window" )"   # sets X, Y, WIDTH and HEIGHT
    xdotool windowfocus "$window" mousemove $(( X + WIDTH * 2 / 5 )) $(( Y + HEIGHT - 219 )) click 1   # the name
    sleep 1

    if [ -n "$typed" ]; then
        xdotool key ctrl+a
        xdotool type "$typed"
        sleep 1
    fi

    xdotool key Tab   # to the description
    xdotool type "edited"
    sleep 1
    xdotool mousemove $(( X + WIDTH - 60 )) $(( Y + HEIGHT - 23 )) click 1   # OK
    sleep 2

    window=$( wait_window 'Footprint Editor' )
    xdotool windowfocus "$window" mousemove 700 800
    sleep 1
    xdotool key ctrl+s

    for (( i = 0; i < 20; i++ )); do
        grep -qF '(descr "edited")' "$dir/fp.pretty"/*.kicad_mod && break
        sleep 0.5
    done

    sleep 1   # a renamed footprint is saved before the old one is deleted
    kill -9 $editor
    wait $editor 2>/dev/null
    editor=

    local files=$( cd "$dir/fp.pretty" && ls -Q *.kicad_mod )

    [ "$files" = "\"$expected.kicad_mod\"" ] || fail "'$old' edited, name typed '$typed': the library holds $files"
    grep -qF "(footprint \"$expected\"" "$dir/fp.pretty/$expected.kicad_mod" || fail "'$expected' has another name inside"
    grep -qF '(descr "edited")' "$dir/fp.pretty/$expected.kicad_mod" || fail "'$expected' was not edited"
}

check "NVM" " NVMX " "NVMX"
check "NVM " "" "NVM "

echo "OK: outer whitespace is trimmed from an edited footprint name, and an unedited name is left alone."
