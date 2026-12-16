#!/usr/bin/env bash
# Round-trip test of `anytone-cli build` inputs: every file flag and settings key must reach the radio image and decode back.
#   run.sh <anytone-cli> [baseline.atd]       baseline defaults to `anytone-cli new`
# Fails when a field is silently dropped (dryrun DROPPED/CHANGED), when an expected value is missing from the
# decoded image (a parser that sets nothing), when a bad input is accepted, or when a command that must refuse
# (write without --yes, write of a codeplug that fails the round trip, a mistyped flag) does anything else.
# No test opens a real serial port: every port argument is a path that does not exist.
set -u
CLI=${1:?usage: run.sh <anytone-cli> [baseline.atd]}
HERE=$(cd "$(dirname "$0")" && pwd)
command -v python3 >/dev/null || { echo "FAIL: python3 is required"; exit 1; }
IN=$HERE/inputs
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
export QT_QPA_PLATFORM=offscreen
BASE=${2:-}
if [ -z "$BASE" ]; then "$CLI" new "$W/base.atd" >/dev/null 2>&1 || { echo "FAIL: cannot create baseline"; exit 1; }; BASE=$W/base.atd; fi

failures=0
fail(){ echo "FAIL: $*"; failures=$((failures + 1)); }
pass(){ echo "ok:   $*"; }

ALL=(--clear-channels --talkgroups "$IN/talkgroups.csv" --radio-ids "$IN/radio_ids.csv" --rxgroups "$IN/rxgroups.csv"
     --roaming-channels "$IN/roaming_channels.csv" --roaming-zones "$IN/roaming_zones.csv" --channels "$IN/channels.csv"
     --zones "$IN/zones.csv" --scanlists "$IN/scanlists.csv" --settings "$IN/settings.json" --contacts "$IN/contacts.csv"
     --fm-broadcast "$IN/fm_broadcast.csv" --hotkeys "$IN/hotkeys.csv" --sms "$IN/sms.txt")

# 1. build with every flag, applied settings diff is printed
"$CLI" build "$BASE" "$W/all.atd" "${ALL[@]}" >"$W/build.out" 2>"$W/build.err" || { fail "build with all flags: $(grep -v '^Skipping\|^CSV:' "$W/build.err" | head -5)"; }
grep -q '^setting optional.roaming_zone: .* -> 1 (WEST)' "$W/build.out" && pass "settings diff printed" || fail "settings diff missing"
grep -q '^prefab sms: 4' "$W/build.out" && pass "prefab sms counted" || fail "prefab sms not counted"
grep -q '^contacts: 2' "$W/build.out" && grep -q 'K2ABC' "$W/all.atd" && pass "contacts stored in the .atd" || fail "contacts not stored"

# 2. encode to a radio image, decode, compare; then assert the decoded values
"$CLI" dryrun "$W/all.atd" --fields --dump "$W/image.bin" >"$W/dry.out" 2>/dev/null; rc=$?
grep -a -E '^(DROPPED|CHANGED)' "$W/dry.out" | head -20
[ $rc -eq 0 ] && grep -a -q '^OK:' "$W/dry.out" && pass "dryrun round trip" || fail "dryrun round trip (exit $rc)"
while IFS= read -r line; do
  grep -a -qxF -- "$line" "$W/dry.out" || fail "missing after round trip: $line"
done < "$HERE/expected_fields.txt"
[ $failures -eq 0 ] && pass "all $(wc -l < "$HERE/expected_fields.txt" | tr -d ' ') expected fields present"

# startup selection sits where qdmr documents it (D878UV general settings 0x2500000: defaultChannels 0xd7, zone A/B 0xd8/0xd9,
# channel A/B 0xda/0xdb, default roaming zone 0xdc): on, SIMPLEX(0), DMR(1), W2ABC North(1), Bob Call(2), roaming WEST(1)
got=$(od -An -tx1 -j $((0x25000d7)) -N 6 "$W/image.bin" | tr -d ' \n')
[ "$got" = "010001010201" ] && pass "startup bytes at 0x25000d7: $got" || fail "startup bytes at 0x25000d7 are '$got', want 010001010201"

# channel DMR Mode is 0x21 bits 2-3 of each 0x40 entry at 0x800000 (128 per 0x40000 block) (0 DMO Simplex, 1 Repeater, 2 DCDM, 3 DCDM TS Split);
# 0x34 bit 1 (through mode) stays clear. Slots 102 Repeater, 103 DCDM TS Split, 301 DMO Simplex.
dmr_mode(){ echo $(( ($(od -An -tu1 -j $((0x800000 + ($1 - 1) / 128 * 0x40000 + ($1 - 1) % 128 * 0x40 + 0x21)) -N 1 "$W/image.bin") >> 2) & 3 )); }
through(){ echo $(( ($(od -An -tu1 -j $((0x800000 + ($1 - 1) / 128 * 0x40000 + ($1 - 1) % 128 * 0x40 + 0x34)) -N 1 "$W/image.bin") >> 1) & 1 )); }
got="$(dmr_mode 102)$(dmr_mode 103)$(dmr_mode 301) $(through 102)$(through 103)"
[ "$got" = "130 00" ] && pass "channel dmr mode bits: $got" || fail "channel dmr mode bits are '$got', want '130 00'"

# FW 4.00 reads channel 0x21 bit 0 as the time slot (0 TS1, 1 TS2) and bit 1 as SMS confirmation: the radio's channel
# menu writes bit 0 and then programs the call slot as bit0+1. Slot 102 is TS1 with SMS confirmation, 103 is TS2 without.
slot_bits(){ echo $(( $(od -An -tu1 -j $((0x800000 + ($1 - 1) / 128 * 0x40000 + ($1 - 1) % 128 * 0x40 + 0x21)) -N 1 "$W/image.bin") & 3 )); }
got="$(slot_bits 102)$(slot_bits 103)"
[ "$got" = "21" ] && pass "channel time slot is 0x21 bit 0, SMS confirmation bit 1: $got" || fail "channel 0x21 low bits are '$got', want '21' (TS2 = bit 0, SMS confirmation = bit 1)"

# Digi APRS report slots at 0x2501079.. hold 0 (keep the channel's slot), 1 (TS1) or 2 (TS2): FW 4.00 writes value-1 into
# the report channel's slot bit when the value is not 0. Inputs ask for Slot 2 and Slot 1.
got=$(od -An -tx1 -j $((0x2501079)) -N 2 "$W/image.bin" | tr -d ' \n')
[ "$got" = "0201" ] && pass "digital report slot bytes: $got" || fail "digital report slot bytes are '$got', want 0201"

# prefab SMS as the stock CPS writes them: bytemap 0x1640800 (100 bytes, 0x00 used, 0xff free, then zeros),
# linked list 0x1640000 (next at +2, 0xff after the last; own index at +3; free elements zero),
# bodies 0x2140000 (0x100 each)
got=$(od -An -tx1 -j $((0x1640800)) -N 6 "$W/image.bin" | tr -d ' \n')
[ "$got" = "00000000ffff" ] && pass "sms bytemap: $got" || fail "sms bytemap is '$got', want 00000000ffff"
got=$(od -An -tx1 -j $((0x1640862)) -N 4 "$W/image.bin" | tr -d ' \n')
[ "$got" = "ffff0000" ] && pass "sms bytemap ends at 100 entries" || fail "sms bytemap tail is '$got', want ffff0000"
got=$(od -An -v -tx1 -j $((0x1640000)) -N 0x44 "$W/image.bin" | tr -d ' \n')
want="00000100000000000000000000000000""00000201000000000000000000000000""00000302000000000000000000000000""0000ff03000000000000000000000000""00000000"
[ "$got" = "$want" ] && pass "sms linked list as the CPS writes it" || fail "sms list is '$got', want '$want'"
got=$(dd if="$W/image.bin" bs=1 skip=$((0x2140100)) count=9 2>/dev/null)
[ "$got" = "what's up" ] && pass "sms body 2 at 0x2140100" || fail "sms body 2 is '$got'"

# hot keys (qdmr hotkey layout, 0x30 each at 0x25c0500): Hot Key 1 = call, digital, private call, contact 3; Func Key+0 (slot 7) = group call, contact 1
got=$(od -An -tx1 -j $((0x25c0500)) -N 8 "$W/image.bin" | tr -d ' \n'); got2=$(od -An -tx1 -j $((0x25c0500 + 6*0x30)) -N 8 "$W/image.bin" | tr -d ' \n')
[ "$got" = "0000010103000000" ] && [ "$got2" = "0000010001000000" ] && pass "hot key bytes: $got $got2" || fail "hot key bytes '$got' '$got2'"
# Hot Key 3 = Call Tip (digital call type 4) to contact 3
got=$(od -An -tx1 -j $((0x25c0500 + 2*0x30)) -N 8 "$W/image.bin" | tr -d ' \n')
[ "$got" = "0000010403000000" ] && pass "call tip hot key bytes: $got" || fail "call tip hot key bytes '$got'"

# exactly 3 messages: bytemap, list and bank 0 (whole 0x800)
printf 'one\ntwo\nthree\n' > "$W/sms3.txt"
"$CLI" build "$BASE" "$W/sms3.atd" --sms "$W/sms3.txt" >/dev/null 2>&1 && "$CLI" dryrun "$W/sms3.atd" --dump "$W/sms3.bin" >/dev/null 2>&1 || fail "3-message sms build/dryrun"
got=$(od -An -tx1 -j $((0x1640800)) -N 5 "$W/sms3.bin" | tr -d ' \n')
[ "$got" = "000000ffff" ] && pass "3 sms bytemap" || fail "3 sms bytemap '$got'"
got=$(od -An -v -tx1 -j $((0x1640000)) -N 0x34 "$W/sms3.bin" | tr -d ' \n')
want="00000100000000000000000000000000""00000201000000000000000000000000""0000ff02000000000000000000000000""00000000"
[ "$got" = "$want" ] && pass "3 sms linked list" || fail "3 sms list '$got'"
got=$(od -An -c -j $((0x2140000)) -N 3 "$W/sms3.bin" | tr -d ' \n'); got2=$(od -An -c -j $((0x2140100)) -N 3 "$W/sms3.bin" | tr -d ' \n'); got3=$(od -An -c -j $((0x2140200)) -N 5 "$W/sms3.bin" | tr -d ' \n')
[ "$got$got2$got3" = "onetwothree" ] && pass "3 sms bodies at 0x100 stride" || fail "3 sms bodies '$got$got2$got3'"
got=$(od -An -tx1 -j $((0x2140300)) -N 0x500 -v "$W/sms3.bin" | tr -d ' \n' | tr -d '0'); [ -z "$got" ] && pass "bank 0 padded with zeros to 0x800" || fail "bank padding not zero"

# unset hot keys keep "no contact" (0xffffffff at +4 of each 0x30 entry at 0x25c0500); a 0 there dials contact 0
got=$(od -An -tx1 -j $((0x25c0534)) -N 4 "$W/image.bin" | tr -d ' \n')
[ "$got" = "ffffffff" ] && pass "unset hot key has no contact: $got" || fail "unset hot key contact bytes are '$got', want ffffffff"

# 3. spec.json flow of tools/make_codeplug_csv.py: zone A/B channels come from the zones CSV
python3 "$HERE/../../tools/make_codeplug_csv.py" "$HERE/spec.json" "$W/spec" >/dev/null || fail "make_codeplug_csv.py"
"$CLI" build "$BASE" "$W/spec.atd" --clear-channels --channels "$W/spec/channels.csv" --zones "$W/spec/zones.csv" \
  --scanlists "$W/spec/scanlists.csv" --talkgroups "$IN/talkgroups.csv" --radio-ids "$IN/radio_ids.csv" --rxgroups "$IN/rxgroups.csv" \
  >/dev/null 2>"$W/spec.err" || fail "spec build: $(grep -v '^Skipping\|^CSV:' "$W/spec.err" | head -3)"
"$CLI" dryrun "$W/spec.atd" --fields >"$W/spec.out" 2>/dev/null || fail "spec dryrun"
while IFS= read -r line; do
  grep -a -qxF -- "$line" "$W/spec.out" || fail "spec flow missing: $line"
done < "$HERE/expected_spec_fields.txt"
[ $failures -eq 0 ] && pass "spec.json flow: zone A/B and receive group links"

# 4. bad input is rejected with a message, never silently dropped
expect_reject(){ # <description> <stderr pattern> <build args...>
  local what=$1 pat=$2; shift 2
  if "$CLI" build "$BASE" "$W/bad.atd" "$@" >/dev/null 2>"$W/bad.err"; then fail "accepted: $what"
  elif grep -q -- "$pat" "$W/bad.err"; then pass "rejected: $what"
  else fail "rejected without the expected message ($pat): $what: $(grep -v '^Skipping\|^CSV:' "$W/bad.err" | head -2)"; fi
}
mkdir -p "$W/bad"
# rejects <description> <pattern> <flag> <file>: the default inputs with one file swapped for a bad one
default_input(){
  case $1 in
    talkgroups) echo "$IN/talkgroups.csv";; radio-ids) echo "$IN/radio_ids.csv";; rxgroups) echo "$IN/rxgroups.csv";;
    roaming-channels) echo "$IN/roaming_channels.csv";; roaming-zones) echo "$IN/roaming_zones.csv";;
    channels) echo "$IN/channels.csv";; zones) echo "$IN/zones.csv";; scanlists) echo "$IN/scanlists.csv";;
    settings) echo "$IN/settings.json";;
  esac
}
swap_reject(){
  local what=$1 pat=$2 swapflag=$3 file=$4 args=(--clear-channels) f
  for f in talkgroups radio-ids rxgroups roaming-channels roaming-zones channels zones scanlists settings; do
    if [ "$f" = "$swapflag" ]; then args+=("--$f" "$file"); else args+=("--$f" "$(default_input $f)"); fi
  done
  expect_reject "$what" "$pat" "${args[@]}"
}
echo '{"optional.no_such_field": 1}' > "$W/bad/s1.json"
swap_reject "unknown settings key" 'Valid keys in group' settings "$W/bad/s1.json"
echo '{"optional.roaming_zone": "NOPE"}' > "$W/bad/s2.json"
swap_reject "unknown roaming zone name" "no roaming zone named" settings "$W/bad/s2.json"
echo '{"aprs.digital_report_slot_1": 3}' > "$W/bad/s3.json"
swap_reject "APRS slot out of range" "slot must be 0 (channel slot), 1 or 2" settings "$W/bad/s3.json"
printf 'No.,Group Name,Members\n1,Local,TAC310|Nobody\n' > "$W/bad/rx.csv"
swap_reject "receive group with unknown talkgroup" "no talkgroup named or numbered 'Nobody'" rxgroups "$W/bad/rx.csv"
printf 'Zone Name,Members\nEAST,RC One|Ghost\n' > "$W/bad/rz.csv"
swap_reject "roaming zone with unknown channel" "no roaming channel named 'Ghost'" roaming-zones "$W/bad/rz.csv"
printf 'No.,Radio ID,Name\n1,0,Alice\n' > "$W/bad/id.csv"
swap_reject "radio id 0" "Radio ID must be" radio-ids "$W/bad/id.csv"
printf 'No.,Radio ID,Name\n1,3123456,Other\n' > "$W/bad/id2.csv"
swap_reject "channel uses a radio id name that is not in --radio-ids" "unknown radio id" radio-ids "$W/bad/id2.csv"
sed 's/,Bob Private,/,Nobody Private,/' "$IN/channels.csv" > "$W/bad/ch.csv"
swap_reject "unknown private call contact" "unknown contact Nobody Private" channels "$W/bad/ch.csv"
sed 's/,Digital,2,/,Digital,9,/' "$IN/channels.csv" > "$W/bad/ch2.csv"
swap_reject "digital APRS report channel 9" "invalid Digital APRS Report Channel" channels "$W/bad/ch2.csv"
sed 's/^1,SIMPLEX,0,\(.*\),W2ABC North,444.12500,449.12500,GMRS 1/1,SIMPLEX,0,\1,K2ABC TS1,444.50000,449.50000,GMRS 1/' "$IN/zones.csv" > "$W/bad/z.csv"
swap_reject "zone A channel that is not a member" "A channel K2ABC TS1 is not a member" zones "$W/bad/z.csv"
sed 's/,K2ABC TS1,Selected,/,Ghost,Selected,/' "$IN/scanlists.csv" > "$W/bad/sl.csv"
swap_reject "scan list priority channel that is not a member" "priority channel Ghost is not a member" scanlists "$W/bad/sl.csv"
sed 's/,2.5,1.5,/,9.9,1.5,/' "$IN/scanlists.csv" > "$W/bad/sl2.csv"
swap_reject "scan list dwell not on the 0.1 s grid" "Dwell Time must be one of" scanlists "$W/bad/sl2.csv"
printf 'Name,Frequency\nAM,88.0\nAIR,121.5\n' > "$W/bad/fm1.csv"
expect_reject "FM broadcast frequency outside 87.5-108" "frequency must be 87.5-108" --fm-broadcast "$W/bad/fm1.csv"
printf 'Name,Frequency\nA,93.9\nB,93.9\n' > "$W/bad/fm2.csv"
expect_reject "FM broadcast duplicate frequency" "duplicate frequency" --fm-broadcast "$W/bad/fm2.csv"
{ echo 'Name,Frequency'; for i in $(seq 0 100); do echo "S$i,$(awk "BEGIN{printf \"%.1f\", 88+$i*0.1}")"; done; } > "$W/bad/fm3.csv"
expect_reject "FM broadcast over 100 rows" "holds 100 FM broadcast" --fm-broadcast "$W/bad/fm3.csv"

printf 'Key,Call,Contact\nHot Key 1,Private Call,Nobody\n' > "$W/bad/hk1.csv"
expect_reject "hot key with an unknown contact" "unknown contact" --hotkeys "$W/bad/hk1.csv"
printf 'Key,Call,Contact\nHot Key 9,Private Call,Bob Private\n' > "$W/bad/hk2.csv"
expect_reject "unknown hot key slot" "unknown key" --talkgroups "$IN/talkgroups.csv" --hotkeys "$W/bad/hk2.csv"
printf 'one\n%0100d\n' 0 > "$W/bad/sms1.txt"
expect_reject "prefab sms over 99 characters" "holds 99" --sms "$W/bad/sms1.txt"
seq 1 101 > "$W/bad/sms2.txt"
expect_reject "more than 100 prefab sms" "holds 100" --sms "$W/bad/sms2.txt"

# 5. command line: a mistyped or repeated flag is an error, never a silently ignored input
refuses(){ # <description> <exit code> <stderr pattern> <stderr pattern that must be absent or -> <command...>
  local what=$1 want=$2 pat=$3 absent=$4; shift 4
  "$@" >"$W/r.out" 2>"$W/r.err"; local rc=$?
  if [ $rc -ne $want ]; then fail "$what: exit $rc, want $want"
  elif ! grep -a -q -- "$pat" "$W/r.err"; then fail "$what: message '$pat' missing: $(grep -a -v '^CSV:\|^Skipping' "$W/r.err" | head -2)"
  elif [ "$absent" != - ] && grep -a -q -- "$absent" "$W/r.err"; then fail "$what: reached '$absent'"
  else pass "$what"; fi
}
refuses "unknown build flag" 2 "unknown argument --chanels" - "$CLI" build "$BASE" "$W/x.atd" --chanels "$IN/channels.csv"
refuses "build flag without a value" 2 "--channels needs a value" - "$CLI" build "$BASE" "$W/x.atd" --channels
refuses "build flag given twice" 2 "--sms given twice" - "$CLI" build "$BASE" "$W/x.atd" --sms "$IN/sms.txt" --sms "$IN/sms.txt"
refuses "unknown dryrun flag" 2 "unknown argument --bogus" - "$CLI" dryrun "$BASE" --bogus
refuses "no command" 2 "usage:" - "$CLI"
[ ! -e "$W/x.atd" ] && pass "refused builds leave no output file" || fail "a refused build wrote $W/x.atd"
"$CLI" --help >"$W/help.out" 2>/dev/null && grep -q '^usage:' "$W/help.out" && pass "--help prints the usage on stdout, exit 0" || fail "--help"

# 6. nothing but `write --yes` of a codeplug that passed the check reaches the port
NOPORT=$W/no-such-port
refuses "write without --yes" 2 "refusing to write without --yes" "cannot connect" "$CLI" write "$NOPORT" "$W/all.atd"
sed 's/your_call="[^"]*"/your_call="TOOLONGCALLSIGN"/' "$W/all.atd" > "$W/bad_roundtrip.atd"
"$CLI" dryrun "$W/bad_roundtrip.atd" >"$W/dry_bad.out" 2>/dev/null; rc=$?
[ $rc -eq 1 ] && grep -a -q '^CHANGED' "$W/dry_bad.out" && grep -a -q '^MISMATCH' "$W/dry_bad.out" && pass "dryrun exits 1 when a value does not survive" || fail "dryrun of a lossy codeplug: exit $rc"
refuses "write of a codeplug that fails the round trip" 2 "refusing: the codeplug does not survive" "cannot connect" "$CLI" write "$NOPORT" "$W/bad_roundtrip.atd" --yes
"$CLI" build "$BASE" "$W/empty.atd" --clear-channels >/dev/null 2>&1
refuses "write of a codeplug without channels" 2 "codeplug has no channels" "cannot connect" "$CLI" write "$NOPORT" "$W/empty.atd" --yes
refuses "write of a good codeplug reaches the port step last" 1 "cannot connect to" - "$CLI" write "$NOPORT" "$W/all.atd" --yes
refuses "write with a stray argument" 2 "unknown argument --force" "cannot connect" "$CLI" write "$NOPORT" "$W/all.atd" --yes --force
refuses "read checks the output path before connecting" 1 "cannot write" "cannot connect" "$CLI" read "$NOPORT" "$W/no-dir/out.atd"
refuses "peek rejects an unaligned range" 2 "bad range" "cannot connect" "$CLI" peek "$NOPORT" "$W/peek.bin" 1:10
refuses "peek rejects a range past the address space" 2 "bad range" "cannot connect" "$CLI" peek "$NOPORT" "$W/peek.bin" 7fffff00:100
[ ! -e "$W/peek.bin" ] && pass "refused peek leaves no output file" || fail "refused peek wrote $W/peek.bin"
refuses "dryrun --dump into a missing directory" 1 "cannot write" - "$CLI" dryrun "$BASE" --dump "$W/no-dir/image.bin"

# 7. start-up, memory and priority zones by name, as flags and as settings
ZONES=(--startup-zone-a DMR --startup-channel-a "Bob Call" --startup-zone-b SIMPLEX --startup-channel-b "GMRS 1"
       --mem-zone-a DMR --mem-zone-b SIMPLEX --priority-zone-a DMR --priority-zone-b SIMPLEX)
"$CLI" build "$W/all.atd" "$W/zones.atd" "${ZONES[@]}" >/dev/null 2>"$W/zones.err" || fail "zone flags build: $(grep -a -v '^CSV:' "$W/zones.err" | head -3)"
"$CLI" dryrun "$W/zones.atd" --dump "$W/zones.bin" >"$W/zones.out" 2>/dev/null && grep -a -q '^OK:' "$W/zones.out" && pass "zone flags survive the round trip" || fail "zone flags dryrun"
# 0x25000d7: start-up on, zone A DMR(1), zone B SIMPLEX(0), channel A Bob Call (3rd member of DMR), channel B GMRS 1 (1st of SIMPLEX)
got=$(od -An -tx1 -j $((0x25000d7)) -N 5 "$W/zones.bin" | tr -d ' \n')
[ "$got" = "0101000200" ] && pass "start-up zone/channel flags: $got" || fail "start-up bytes are '$got', want 0101000200"
got=$(od -An -tx1 -j $((0x250001f)) -N 2 "$W/zones.bin" | tr -d ' \n')
[ "$got" = "0100" ] && pass "memory zone flags: $got" || fail "memory zone bytes are '$got', want 0100"
# the priority zone byte is the zone id, 0xff = off
got=$(od -An -tx1 -j $((0x250006f)) -N 2 "$W/zones.bin" | tr -d ' \n')
[ "$got" = "0100" ] && pass "priority zone flags: $got" || fail "priority zone bytes are '$got', want 0100 (zone ids DMR=1, SIMPLEX=0)"
echo '{"optional.priority_zone_a": "DMR", "optional.priority_zone_b": "Off"}' > "$W/pz.json"
"$CLI" build "$W/all.atd" "$W/pz.atd" --settings "$W/pz.json" >"$W/pz.out" 2>/dev/null && "$CLI" dryrun "$W/pz.atd" --dump "$W/pz.bin" >/dev/null 2>&1
grep -q '^setting optional.priority_zone_a: .* -> 2 (DMR)' "$W/pz.out" && pass "priority zone setting names the zone" || fail "priority zone setting diff: $(grep priority "$W/pz.out")"
got=$(od -An -tx1 -j $((0x250006f)) -N 2 "$W/pz.bin" | tr -d ' \n')
[ "$got" = "01ff" ] && pass "priority zone setting bytes: $got" || fail "priority zone setting bytes are '$got', want 01ff"
refuses "unknown start-up zone" 1 "unknown zone Nowhere" - "$CLI" build "$W/all.atd" "$W/x.atd" --startup-zone-a Nowhere
refuses "start-up channel outside the zone" 1 "not a member of the selected zone" - "$CLI" build "$W/all.atd" "$W/x.atd" --startup-zone-a DMR --startup-channel-a "GMRS 1"

# 8. settings: master ID, gps.* aliases, every registry key, string widths
echo '{"master_id.used": 1}' > "$W/mid.json"
"$CLI" build "$BASE" "$W/mid.atd" --settings "$W/mid.json" >/dev/null 2>&1 && "$CLI" dryrun "$W/mid.atd" --fields >"$W/mid.out" 2>/dev/null
grep -a -q '^field setting master_id.used=1' "$W/mid.out" && grep -a -q '^OK:' "$W/mid.out" && pass "master_id.used round trip" || fail "master_id.used round trip"
cat > "$W/gps.json" <<'EOF'
{"gps.power": 1, "gps.positioning": 1, "gps.interval": 45, "gps.mode": 1, "gps.roaming": 1, "gps.time_zone": 5,
 "gps.distance_unit": 1, "gps.startup_test": 1, "gps.template_information": 1, "gps.information_char": "ab"}
EOF
"$CLI" build "$BASE" "$W/gps.atd" --settings "$W/gps.json" >"$W/gps.out" 2>/dev/null; rc=$?
missing=""
for t in gps_power gps_positioning ranging_interval gps_mode gps_roaming time_zone distance_unit startup_gps_test gps_template_information gps_information_char; do
  grep -q "^setting optional.$t: " "$W/gps.out" || missing="$missing $t"
done
[ $rc -eq 0 ] && [ -z "$missing" ] && pass "all 10 gps.* aliases reach their optional.* field" || fail "gps.* aliases (exit $rc), not applied:$missing"
echo '{"gps.power": 1, "optional.gps_power": 0}' > "$W/dup.json"
refuses "alias and target of the same field in one file" 1 "second time" - "$CLI" build "$BASE" "$W/x.atd" --settings "$W/dup.json"

# every key of cli/settings_fields.inc, set to a value that is not the default, must survive the encode/decode round trip
python3 - "$HERE/../../cli/settings_fields.inc" "$W/allkeys.json" <<'EOF' || fail "cannot generate the all-keys settings file"
import json, re, sys
out = {}
for group, kind, name in re.findall(r"^FIELD\((\w+),\s*(\w+),\s*(\w+)\)", open(sys.argv[1]).read(), re.M):
    key = group + "." + name
    out[key] = {"STR": "a" if name in ("aprs_symbol", "map_icon") else "ab", "BOOL": True, "DBL": 12.5, "U32": 1000}.get(kind, 1)
out["optional.poweron_display_1"] = "ab"
out["optional.poweron_display_2"] = "ab"
out["master_id.used"] = True
json.dump(out, open(sys.argv[2], "w"))
print(len(out))
EOF
nkeys=$(python3 -c 'import json,sys; print(len(json.load(open(sys.argv[1]))))' "$W/allkeys.json")
"$CLI" build "$BASE" "$W/allkeys.atd" --settings "$W/allkeys.json" >"$W/allkeys.out" 2>"$W/allkeys.err"; rc=$?
applied=$(grep -c '^setting ' "$W/allkeys.out")
[ $rc -eq 0 ] && [ "$applied" -eq "$nkeys" ] && pass "all $nkeys settings keys accepted" || fail "all-keys build: exit $rc, $applied of $nkeys applied: $(grep -a -v '^CSV:\|^Skipping' "$W/allkeys.err" | head -2)"
"$CLI" dryrun "$W/allkeys.atd" >"$W/allkeys.dry" 2>/dev/null; rc=$?
grep -a -E '^(DROPPED|CHANGED)' "$W/allkeys.dry" | head -5
[ $rc -eq 0 ] && grep -a -q '^OK:' "$W/allkeys.dry" && pass "all $nkeys settings keys survive the round trip" || fail "all-keys round trip (exit $rc)"

# string fields hold a fixed number of bytes in the image: the maximum is accepted and kept, one byte more is refused
widths="optional.poweron_password_char:8 optional.gps_information_char:32 aprs.to_call:6 aprs.your_call:6 aprs.digipeater_path:56 aprs.sending_text:60"
python3 - "$W/maxstr.json" $widths <<'EOF'
import json, sys
json.dump({k: "a" * int(n) for k, n in (a.split(":") for a in sys.argv[2:])} | {"aprs.aprs_symbol": "/", "aprs.map_icon": ">"}, open(sys.argv[1], "w"))
EOF
"$CLI" build "$BASE" "$W/maxstr.atd" --settings "$W/maxstr.json" >/dev/null 2>&1 && "$CLI" dryrun "$W/maxstr.atd" >"$W/maxstr.out" 2>/dev/null && grep -a -q '^OK:' "$W/maxstr.out" && pass "string fields at their full width survive the round trip" || fail "full-width strings"
for kv in $widths; do
  k=${kv%%:*}; n=${kv##*:}
  python3 -c 'import json,sys; json.dump({sys.argv[1]: "a" * (int(sys.argv[2]) + 1)}, open(sys.argv[3], "w"))' "$k" "$n" "$W/long.json"
  refuses "$k longer than $n bytes" 1 "at most $n bytes" - "$CLI" build "$BASE" "$W/x.atd" --settings "$W/long.json"
done
echo '{"aprs.aprs_symbol": "ab"}' > "$W/sym.json"
refuses "APRS symbol of two characters" 1 "exactly one printable ASCII character" - "$CLI" build "$BASE" "$W/x.atd" --settings "$W/sym.json"

# 9. a partial import changes only what it names
head -1 "$IN/channels.csv" > "$W/partial.csv"; grep '^101,' "$IN/channels.csv" | sed 's/,High,25K,/,Low,25K,/' >> "$W/partial.csv"
"$CLI" build "$W/all.atd" "$W/partial.atd" --channels "$W/partial.csv" >/dev/null 2>"$W/partial.err" || fail "partial channels build: $(grep -a -v '^CSV:\|^Skipping' "$W/partial.err" | head -2)"
"$CLI" dryrun "$W/partial.atd" --fields >"$W/partial.out" 2>/dev/null
for want in 'GMRS 1@462.56250/462.56250 = .* scanlist GMRS rxgroup None' 'K2ABC TS1@444.50000/449.50000 = .* scanlist LOCAL rxgroup Local ' 'K2ABC TS2@444.50000/449.50000 = .* scanlist LOCAL rxgroup Wide '; do
  grep -a -q "^field channel $want" "$W/partial.out" && pass "partial --channels keeps ${want%% =*}" || fail "partial --channels lost the links of ${want%% =*}"
done
# replaced scan lists are found again by name, whatever their order
{ head -1 "$IN/scanlists.csv"; tail -1 "$IN/scanlists.csv"; sed -n 2p "$IN/scanlists.csv"; } > "$W/scanlists_swapped.csv"
"$CLI" build "$W/all.atd" "$W/swapped.atd" --scanlists "$W/scanlists_swapped.csv" >/dev/null 2>"$W/swapped.err" || fail "scan list only build: $(grep -a -v '^CSV:\|^Skipping' "$W/swapped.err" | head -2)"
"$CLI" dryrun "$W/swapped.atd" --fields >"$W/swapped.out" 2>/dev/null
grep -a -q '^field channel GMRS 1@.* scanlist GMRS ' "$W/swapped.out" && grep -a -q '^field channel K2ABC TS1@.* scanlist LOCAL ' "$W/swapped.out" && pass "--scanlists alone keeps every channel on its list by name" || fail "--scanlists alone moved channels to other lists"
{ head -1 "$IN/scanlists.csv"; sed -n 3p "$IN/scanlists.csv"; } > "$W/scanlists_one.csv"
"$CLI" build "$W/all.atd" "$W/dropped.atd" --scanlists "$W/scanlists_one.csv" >/dev/null 2>"$W/dropped.err"
"$CLI" dryrun "$W/dropped.atd" --fields >"$W/dropped.out" 2>/dev/null
grep -a -q '^field channel GMRS 1@.* scanlist None ' "$W/dropped.out" && grep -a -q 'is not in --scanlists' "$W/dropped.err" && pass "a channel whose scan list left --scanlists gets None and a warning" || fail "channel of a removed scan list"

# 10. friends list: Call Alert bit 4 of private-call contacts
printf '\xef\xbb\xbfName,DMR ID\nAlice,3123456\nNew Friend,4000001\n' > "$W/friends.csv"
"$CLI" build "$BASE" "$W/friends.atd" --contacts "$IN/contacts.csv" --friends "$W/friends.csv" >"$W/friends.out" 2>/dev/null; rc=$?
grep -q '^friends: 2' "$W/friends.out" && grep -q 'info="3123456|0|16|K2ABC|Alice|' "$W/friends.atd" && grep -q 'info="4000001|0|16||New Friend|' "$W/friends.atd" && grep -q 'info="3123999|0|0|W2ABC|Ann|' "$W/friends.atd" && [ $rc -eq 0 ] \
  && pass "friends flag set on listed contacts only, missing contact added" || fail "friends build (exit $rc)"
"$CLI" dryrun "$W/friends.atd" --dump "$W/friends.bin" >"$W/friends.dry" 2>/dev/null; rc=$?
grep -a -q '^friends after round trip: 2 (expected 2)' "$W/friends.dry" && grep -a -q '^OK:' "$W/friends.dry" && [ $rc -eq 0 ] && pass "friends survive the round trip" || fail "friends round trip (exit $rc)"
# the contact record: call type, 8-digit BCD id, Call Alert byte (0x10 = friend), then the name
python3 - "$W/friends.bin" <<'EOF' && pass "image holds the friend flag in byte 5 of the contact record" || fail "contact records in the image"
import sys
d = open(sys.argv[1], "rb").read()
sys.exit(0 if d.find(bytes.fromhex("0004000001") + b"\x10New Friend\x00") >= 0 and d.find(bytes.fromhex("0003123999") + b"\x00Ann\x00") >= 0 else 1)
EOF
printf 'Name;DMR ID\nAlice;3123456\n' > "$W/bad/fr1.csv"
expect_reject "friends file with the wrong header" "header must be" --friends "$W/bad/fr1.csv"
printf 'Name,DMR ID\nAlice,3123456\nAlice again,3123456\n' > "$W/bad/fr2.csv"
expect_reject "friends file with a duplicate DMR ID" "duplicate DMR ID" --friends "$W/bad/fr2.csv"
printf 'Name,DMR ID\nAlice,16777216\n' > "$W/bad/fr3.csv"
expect_reject "friends file with a DMR ID above 16777215" "bad DMR ID" --friends "$W/bad/fr3.csv"
printf 'Name,DMR ID\nA name of seventeen,3123456\n' > "$W/bad/fr4.csv"
expect_reject "friends file with a name over 16 bytes" "longer than 16 bytes" --friends "$W/bad/fr4.csv"

# 11. CSV files read by the CLI: quoted commas, rows with the wrong number of cells, limits
printf 'Name,Frequency\n"Smith, Jones",93.9\n' > "$W/fmq.csv"
"$CLI" build "$BASE" "$W/fmq.atd" --fm-broadcast "$W/fmq.csv" >"$W/fmq.out" 2>/dev/null && grep -q '^fm broadcast channels: 1' "$W/fmq.out" && pass "quoted comma in an FM list name" || fail "quoted comma in an FM list name"
printf 'Name,Frequency\nOnlyName\n' > "$W/bad/fm4.csv"
expect_reject "FM list row with a missing cell" "row 1 has 1 cells, the header has 2" --fm-broadcast "$W/bad/fm4.csv"
printf 'Scan List Name,Member,Member RX Frequency,Member TX Frequency\nGMRS,GMRS 1,462.56250\n' > "$W/bad/sl3.csv"
swap_reject "scan list row with a missing cell" "row 1 has 3 cells, the header has 4" scanlists "$W/bad/sl3.csv"
sed 's/^GMRS,GMRS 1,462.56250,462.56250,/GMRS,GMRS 1,462.56250|462.56250,462.56250,/' "$IN/scanlists.csv" > "$W/bad/sl4.csv"
swap_reject "scan list with two RX frequencies for one member" "1 members but 2 RX and 1 TX" scanlists "$W/bad/sl4.csv"
sed 's/^GMRS,/This name is far too long,/' "$IN/scanlists.csv" > "$W/bad/sl5.csv"
swap_reject "scan list name over 16 bytes" "Scan List Name must be 1..16 bytes" scanlists "$W/bad/sl5.csv"
{ head -1 "$IN/scanlists.csv"; sed -n 2p "$IN/scanlists.csv"; sed -n 2p "$IN/scanlists.csv"; } > "$W/bad/sl6.csv"
swap_reject "scan list name used twice" "is used twice" scanlists "$W/bad/sl6.csv"
python3 -c 'import sys; n = 51; print("Scan List Name,Member,Member RX Frequency,Member TX Frequency"); print("BIG," + "|".join("c%d" % i for i in range(n)) + "," + "|".join(["462.56250"] * n) + "," + "|".join(["462.56250"] * n))' > "$W/bad/sl7.csv"
swap_reject "scan list with 51 members" "holds 50" scanlists "$W/bad/sl7.csv"
printf 'Key,Call,Contact\nHot Key 1,Private Call,Bob Private\nHot Key 1,Group Call,TAC310\n' > "$W/bad/hk3.csv"
expect_reject "hot key slot listed twice" "duplicate key" --talkgroups "$IN/talkgroups.csv" --hotkeys "$W/bad/hk3.csv"

# 12. tools/make_codeplug_csv.py rejects a spec it cannot turn into a consistent codeplug
GEN="$HERE/../../tools/make_codeplug_csv.py"
gen_reject(){ # <description> <pattern> <python statement changing the spec s>
  local what=$1 pat=$2
  python3 -c 'import json,sys; s = json.load(open(sys.argv[1])); exec(sys.argv[3]); json.dump(s, open(sys.argv[2], "w"))' "$HERE/spec.json" "$W/gen_spec.json" "$3"
  if python3 "$GEN" "$W/gen_spec.json" "$W/gen_bad" >/dev/null 2>"$W/gen.err"; then fail "accepted: $what"
  elif grep -q -- "$pat" "$W/gen.err"; then pass "rejected: $what"
  else fail "rejected without the expected message ($pat): $what: $(head -2 "$W/gen.err")"; fi
}
gen_reject "zone_order that leaves a zone out" "zone_order must list every zone" 's["zone_order"] = ["GMRS"]'
gen_reject "zone_order with an unknown zone" "zone_order must list every zone" 's["zone_order"] = ["GMRS", "LOCAL", "GHOST"]'
gen_reject "channel name over 16 bytes" "must be 1 to 16 bytes" 's["channels"][0]["name"] = "A name of seventeen"'
gen_reject "zone name with a separator" "must be 1 to 16 bytes" 's["channels"][0]["zone"] = "A|B"'
gen_reject "unknown CTCSS tone" "unknown CTCSS tone" 's["channels"][2]["tone_tx"] = 124.0'
gen_reject "duplicate channel" "duplicate channel" 's["channels"].append(dict(s["channels"][0]))'
gen_reject "color code out of range" "cc must be a whole number 0..15" 's["channels"][3]["cc"] = 16'

if [ $failures -ne 0 ]; then echo "$failures check(s) failed"; exit 1; fi
echo "cli_roundtrip: all checks passed"
