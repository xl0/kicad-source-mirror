#!/usr/bin/env bash
#
# Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25950
#
# Starts kicad with a project which another kicad has open, and cancels the warning about it.
# The second kicad must exit instead of opening without a project.
#
# Runs on a virtual display of its own because it sends key presses.
#
# Usage: cancel_locked_project_e2e.sh /path/to/kicad
#

set -u

KICAD="${1:-}"

if [ ! -x "$KICAD" ]; then
    echo "usage: $0 /path/to/kicad" >&2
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
first=
second=

cleanup()
{
    kill -9 $first $second 2>/dev/null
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

# Print the id of the visible window with this title, waiting up to 60 s for it.
wait_window()
{
    timeout 60 xdotool search --sync --onlyvisible --name "$1" 2>/dev/null | tail -n 1
}

# X11 is what xdotool can drive.
export GDK_BACKEND=x11
export LC_ALL=C.UTF-8
export KICAD_CONFIG_HOME="$tmpdir/config"

# Valid settings and library tables keep the setup wizard away.
version=$( "$( dirname "$KICAD" )/kicad-cli" version | cut -d. -f1,2 )
config="$KICAD_CONFIG_HOME/$version"
mkdir -p "$config"
echo '(sym_lib_table (version 7))' > "$config/sym-lib-table"
echo '(fp_lib_table (version 7))' > "$config/fp-lib-table"
echo '(design_block_lib_table (version 7))' > "$config/design-block-lib-table"
echo '{ "do_not_show_again": { "data_collection_prompt": true, "update_check_prompt": true } }' \
    > "$config/kicad_common.json"
echo '{ "system": { "check_for_kicad_updates": false }, "pcm": { "check_for_updates": false } }' \
    > "$config/kicad.json"

project="$tmpdir/locked_project.kicad_pro"
echo '{}' > "$project"

"$KICAD" "$project" > "$tmpdir/first.log" 2>&1 &
first=$!

[ -n "$( wait_window '^locked_project' )" ] || fail "the first kicad did not open the project"

"$KICAD" "$project" > "$tmpdir/second.log" 2>&1 &
second=$!

warning=$( wait_window '^File Open Warning$' )
[ -n "$warning" ] || fail "no warning about the project being open"

xdotool windowfocus --sync "$warning" key Escape

for (( i = 0; i < 60; i++ )); do
    kill -0 $second 2>/dev/null || break
    sleep 0.5
done

if xdotool search --name '^File Open Warning$' >/dev/null 2>&1; then
    fail "the warning was not cancelled"
fi

if kill -0 $second 2>/dev/null; then
    fail "kicad still runs after opening its project was cancelled"
fi

wait $second
result=$?
second=

# A shell reports death by a signal as 128 + its number; a refused start gives 255.
if [ $result -gt 128 ] && [ $result -lt 255 ]; then
    fail "kicad crashed on exit ($result)"
fi

kill -0 $first 2>/dev/null || fail "the first kicad is gone"
[ -e "$tmpdir/~locked_project.kicad_pro.lck" ] || fail "the lock of the first kicad is gone"

echo "OK: cancelling the warning ends the second kicad."
