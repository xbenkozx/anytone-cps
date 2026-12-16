#!/bin/bash
# anytone-cli firmware against a simulated radio on a pseudo-terminal. No radio is touched.
#   tests/firmware_cli/run.sh <anytone-cli> <firmware-update-test>
# The simulated radio is `firmware-update-test serve`: it prints the name of its port, answers like the bootloader and,
# when it is stopped, prints what it saw ("frames=40 ended=1 flash=equal bad_frames=0").
set -u
cli=$1
sim=$2
work=$(mktemp -d)
server=
trap 'kill $server 2>/dev/null; rm -rf "$work"' EXIT
checks=0
failures=0

check() {   # check <description> <command...>
    local what=$1; shift
    checks=$((checks + 1))
    if ! "$@"; then echo "FAIL: $what"; failures=$((failures + 1)); fi
}
exit_code_is() {   # exit_code_is <expected> <command...>: runs the command with its output in $work/out
    local want=$1; shift
    "$@" > "$work/out" 2>&1
    local got=$?
    [ "$got" -eq "$want" ] || { echo "  exit $got, wanted $want: $(head -c 300 "$work/out")"; return 1; }
}
output_has() { grep -q -- "$1" "$work/out" || { echo "  output lacks '$1': $(head -c 300 "$work/out")"; return 1; }; }
summary_has() { grep -q -- "$1" "$work/serve.out" || { echo "  radio summary lacks '$1': $(tail -1 "$work/serve.out")"; return 1; }; }

start_radio() {   # start_radio [serve options]: sets $port
    : > "$work/serve.out"
    "$sim" serve "$work/pkg.spi" "$@" > "$work/serve.out" 2>&1 &
    server=$!
    port=
    for _ in $(seq 100); do port=$(head -1 "$work/serve.out"); [ -n "$port" ] && break; sleep 0.1; done
    [ -n "$port" ] || { echo "the simulated radio did not start: $(cat "$work/serve.out")"; exit 2; }
}
stop_radio() { kill -TERM $server 2>/dev/null; wait $server 2>/dev/null; server=; }

"$sim" make "$work" || exit 2      # pkg.spi, pkg.CDI, pkg.CDD: a 40 block package for model D878UV2, hardware V100
spi=$work/pkg.spi

# the package alone, no port
check "check accepts a package"          exit_code_is 0 "$cli" firmware check "$spi"
check "check names the blocks"           output_has "in 40 blocks"
check "check prints the checksum"        output_has "sha256 [0-9a-f]\{64\}"
cp "$work"/pkg.CDI "$work"/short.CDI; cp "$work"/pkg.spi "$work"/short.spi; head -c 1279 "$work"/pkg.CDD > "$work"/short.CDD
check "check refuses a short .CDD"       exit_code_is 2 "$cli" firmware check "$work/short.spi"
check "check says which file"            output_has ".CDD file: 1279 bytes"
check "check refuses a missing .CDI"     exit_code_is 2 "$cli" firmware check "$work/none.spi"

# refusals before any port is opened (the port is a path that does not exist)
check "flash needs --yes"                exit_code_is 2 "$cli" firmware flash /nonexistent/port "$spi"
check "flash says so"                    output_has "without --yes"
check "flash refuses an unknown flag"    exit_code_is 2 "$cli" firmware flash /nonexistent/port "$spi" --yes --force
check "flash checks the package first"   exit_code_is 2 "$cli" firmware flash /nonexistent/port "$work/short.spi" --yes
check "flash cannot open the port"       exit_code_is 1 "$cli" firmware flash /nonexistent/port "$spi" --yes
check "flash refuses a bad --baud"        exit_code_is 2 "$cli" firmware flash /nonexistent/port "$spi" --yes --baud fast
check "probe cannot open the port"       exit_code_is 1 "$cli" firmware probe /nonexistent/port
check "ports lists, exit 0"              exit_code_is 0 "$cli" ports

# a radio in update mode
start_radio
check "probe identifies the radio"       exit_code_is 0 "$cli" firmware probe "$port" --baud 115200
check "probe prints model and hardware"  output_has "model 'D878UV2', hardware 'V100'"
stop_radio
check "probe wrote nothing"              summary_has "frames=0 ended=0"

start_radio
check "flash succeeds"                   exit_code_is 0 "$cli" firmware flash "$port" "$spi" --yes --baud 115200
check "flash reports progress"           output_has "100%"
check "flash tells what comes next"      output_has "PTT and PF1"
stop_radio
check "every block arrived intact"       summary_has "frames=40 ended=1 flash=equal bad_frames=0"

# another radio than the package is for
start_radio --model D890UV
check "flash refuses another model"      exit_code_is 1 "$cli" firmware flash "$port" "$spi" --yes --baud 115200
check "flash names both models"          output_has "D890UV"
stop_radio
check "nothing was written"              summary_has "frames=0 ended=0"

start_radio --hardware V200
check "flash refuses another hardware"   exit_code_is 1 "$cli" firmware flash "$port" "$spi" --yes --baud 115200
stop_radio
check "nothing was written either"       summary_has "frames=0 ended=0"

echo "$checks checks, $failures failures"
[ "$failures" -eq 0 ]
