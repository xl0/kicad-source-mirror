#!/usr/bin/env bash
#
# Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25950
#
# Starts kicad with a project which another process has locked, and cancels the warning about it.
# kicad must exit instead of opening without a project.
#
# Usage: cancel_locked_project_e2e.sh /path/to/kicad

set -u

KICAD="$1"

# Use a virtual display of our own, as the test sends key presses.
if [ -z "${KICAD_QA_IN_XVFB:-}" ]; then
    if ! command -v xvfb-run >/dev/null || ! command -v xdotool >/dev/null; then
        echo "SKIP: xvfb-run or xdotool not available" >&2
        exit 77
    fi

    KICAD_QA_IN_XVFB=1 exec xvfb-run -a "$0" "$@"
fi

tmpdir=$( mktemp -d )
pid=
trap 'kill -9 $pid 2>/dev/null; wait; rm -rf "$tmpdir"' EXIT

fail()
{
    echo "FAIL: $1" >&2
    cat "$tmpdir/kicad.log" >&2
    exit 1
}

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

echo '{}' > "$tmpdir/test.kicad_pro"

# Hold the project's lock as another kicad does.
exec 9> "$tmpdir/~test.kicad_pro.lck"
flock 9

"$KICAD" "$tmpdir/test.kicad_pro" > "$tmpdir/kicad.log" 2>&1 &
pid=$!

warning=$( timeout 60 xdotool search --sync --onlyvisible --name '^File Open Warning$' | tail -n 1 )
[ -n "$warning" ] || fail "no warning about the project being open"

xdotool windowfocus --sync "$warning" key Escape

for (( i = 0; i < 60; i++ )); do
    kill -0 $pid 2>/dev/null || break
    sleep 0.5
done

kill -0 $pid 2>/dev/null && fail "kicad still runs after opening its project was cancelled"

# A shell reports death by a signal as 128 + its number; a refused start gives 255.
wait $pid
result=$?
[ $result -gt 128 ] && [ $result -lt 255 ] && fail "kicad crashed on exit ($result)"

echo "OK: cancelling the warning ends kicad."
