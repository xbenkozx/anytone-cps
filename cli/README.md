# anytone-cli

Headless command line tool for the AnyTone AT-D878UVII (firmware 4.00): read a radio into an `.atd` codeplug file, change
it from CSV and JSON files, check that the result survives the radio's encoding, write it back. It uses the same
`anytone-lib` encoder, decoder and serial code as the desktop application, so every `.atd` file opens in the application.

```
cmake -S . -B build -DANYTONE_BUILD_CLI=ON -DANYTONE_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build -R cli_roundtrip --output-on-failure      # no radio needed
build/cli/anytone-cli --help
```

## Workflow

```
anytone-cli read   <port> radio.atd                  radio -> file; keep this file as the backup
anytone-cli build  radio.atd new.atd [flags]         change what the flags name, keep everything else
anytone-cli dryrun new.atd                           encode, decode, compare; exit 1 on any difference
                                                     (--fields lists every value, --dump img.bin saves the 128 MB image)
anytone-cli write  <port> new.atd --yes              dryrun check again, then program the radio
```

`<port>` is the radio's serial port (`/dev/ttyACM0`, `/dev/cu.usbmodem*`, `COM3`). `build` starts from a codeplug read
from the radio, so every setting no flag touches is written back as it was read. `new out.atd` creates a factory-default
codeplug for trying things without a radio. `peek <port> out.bin <hexaddr:hexlen>...` dumps raw memory ranges
(16-byte aligned, at most 0x10000 each) without writing anything.

## Safety

- Only `write` sends data to a radio, and only with `--yes`. `read` and `peek` only read, `new`, `build` and
  `dryrun` never open a serial port.
- `write` first runs the `dryrun` comparison on the file. A value that would be cut off or changed by the encoder
  (a text longer than its field, for example) stops it before the port is opened. It also refuses a codeplug without
  channels.
- The radio must answer as model `ID878UV2`, firmware `V101`; any other radio is refused.
- A mistyped, repeated or value-less flag is an error. Nothing is silently ignored.
- Output files are written all or nothing. `read` and `peek` check that the output file can be written before they
  open the port.
- If the radio stops answering during `read` or `write`, the command exits 1; `read` saves nothing, after a failed
  `write` the radio may hold a partial codeplug: power-cycle it and write again.

Exit codes: 0 success, 1 failure (bad input file, failed comparison, radio error), 2 refused (bad command line, no
`--yes`, codeplug failed the check).

`write` sends what `Device::writeOtherData` writes: channels, zones, scan lists, talkgroups, radio IDs, receive groups,
roaming channels and zones, FM broadcast list, hot keys, prefab SMS, settings, APRS and GPS roaming, keys, tone
settings, analog address book, AM air band and zones, whitelists. It does not send the digital contact database
(`--contacts` and `--friends` change the `.atd` only; the desktop application or `contacts-tool` send it).

## build flags

Files are matched by names and frequencies, never by slot numbers, unless said otherwise.

| Flag | File |
|---|---|
| `--clear-channels` | empty all channels and zones first (without it, channels the CSV does not mention keep their data and links) |
| `--talkgroups f.csv` | `No.,Radio ID,Name,Call Type,Call Alert`; `No.` is the slot (1-10000); Call Type `Private Call`, `Group Call`, `All Call`; Call Alert `None`, `Online Alert` |
| `--channels f.csv` | channels, below; `No.` is the slot (1-4000; the two slots behind are the VFO channels) |
| `--zones f.csv` | `No.,Zone Name,Zone Hide,Zone Channel Member,Zone Channel Member RX Frequency,Zone Channel Member TX Frequency,A Channel,A Channel RX Frequency,A Channel TX Frequency,B Channel,B Channel RX Frequency,B Channel TX Frequency`; members joined by `\|`; at most 250 per zone; A and B, when given, must be members |
| `--scanlists f.csv` | scan lists, below; replaces all scan lists |
| `--radio-ids f.csv` | `No.,Radio ID,Name`; Radio ID 1-16777215, Name at most 26 bytes; replaces all radio IDs |
| `--rxgroups f.csv` | `Group Name,Members`; Members are talkgroup names or group-call DMR IDs joined by `\|`, 1 to 64; name at most 32 bytes; replaces all receive groups |
| `--roaming-channels f.csv` | `Name,Receive Frequency,Transmit Frequency,Color Code,Slot`; Color Code 0-14, Slot 1 or 2, name at most 16 bytes |
| `--roaming-zones f.csv` | `Zone Name,Members`; Members are roaming channel names joined by `\|`, 1 to 64 |
| `--settings f.json` | settings, below |
| `--contacts f.csv` | `No.,Radio ID,Callsign,Name,City,State,Country,Remarks,Call Type,Call Alert`; replaces the contact database in the file. The `Call Alert` column is not applied; use `--friends` |
| `--friends f.csv` | `Name,DMR ID`; exactly these private-call contacts become the friend list (Call Alert bit 4 of the contact record); a missing ID is added as a new contact; name at most 16 bytes |
| `--fm-broadcast f.csv` | `Name,Frequency`; MHz 87.5-108.0, at most 100 rows, no duplicates; the radio stores the frequencies only |
| `--hotkeys f.csv` | `Key,Call,Contact`; Key `Hot Key 1`-`Hot Key 6`, `Func Key+0`-`Func Key+9`, `Func Key+*`, `Func Key+#`; Call `Group Call`, `Private Call`, `All Call`, `Call Tip`; Contact is a unique talkgroup name; other keys stay as read |
| `--sms f.txt` | one prefab SMS per line, printable ASCII, at most 99 characters, at most 100 lines; replaces all |
| `--startup-zone-a NAME` `--startup-zone-b NAME` | start-up zone (also switches "default start-up channel" on) |
| `--startup-channel-a NAME` `--startup-channel-b NAME` | start-up channel, a member of the start-up zone of the same side |
| `--mem-zone-a NAME` `--mem-zone-b NAME` | zone used by side A / B in memory mode |
| `--priority-zone-a NAME` `--priority-zone-b NAME` | priority zone of side A / B |

An unknown name, a member that is not in its zone, an exceeded limit or an unparsable value is an error and `build`
writes nothing. In a CSV file a field may be quoted (`"Smith, Jones"`, `""` for a quote). The scan list, FM broadcast
and hot key files are read by the tool and a row with another number of cells than the header is an error. The other
CSV files go through the application's CSV importer, which skips a row with fewer cells than the header or a `No.`
outside the table without an error (stderr shows `CSV: n rows parsed, m skipped`): compare the channel and zone counts
that `build` prints with the files.

### channels.csv

Required columns: `No.,Channel Name,Receive Frequency,Transmit Frequency,Channel Type,Transmit Power,Band Width`.

| Column | Values |
|---|---|
| Channel Type | `A-Analog`, `D-Digital`, `A+D TX A`, `D+A TX D` |
| Transmit Power | `Low`, `Mid`, `High`, `Turbo` |
| Band Width | `12.5K`, `25K` |
| CTCSS/DCS Decode, CTCSS/DCS Encode | `Off`, a CTCSS tone (`62.5` to `254.1`) or a DCS code (`D023N`, `D023I`) |
| Busy Lock/TX Permit | `Off`, `Different CDT`, `Channel Free` |
| Squelch Mode | `Carrier`, `CTCSS/DCS` |
| PTT ID | `Off`, `Start`, `End`, `Start&End` |
| Color Code, Slot | color code 0-15, slot 1 or 2 (digital channels) |
| Contact TG/DMR ID | DMR ID of a talkgroup in `--talkgroups` (0 for none) |
| Contact | optional, name of a talkgroup or private-call contact (use it for private calls) |
| Radio ID | name of an entry of `--radio-ids` (empty keeps the channel's own) |
| Scan List, Receive Group List | name of a scan list / receive group, `None` or empty for none |
| PTT Prohibit, Reverse, Slot Suit, Call Confirmation, Talk Around(Simplex), Work Alone, Ranging, APRS RX | `Off`, `On` |
| APRS Report Type | optional: `Off`, `Analog`, `Digital` |
| Digital APRS Report Channel | optional: 1-8 |
| Exclude Roaming, SMS Confirmation | optional: `Off`, `On` |
| DMR Mode | optional: `DMO Simplex`, `Repeater`, `DCDM/Double Slot`, `DCDM TS Split` |

A value in an optional column that does not parse is an error. Scan list, receive group, radio ID and contact names are
resolved after all files are read; an unknown one is an error.

### scanlists.csv

Required: `Scan List Name,Member,Member RX Frequency,Member TX Frequency`. Member, RX and TX hold the same number of
entries joined by `|`; a member is the channel with that name, RX and TX. At most 50 members, names of 1 to 16 bytes, no
name twice. Optional columns: `Priority Channel 1`, `Priority Channel 2` (a member name, `Selected` or `Off`),
`Revert Channel` (`Selected`, `Selected + TalkBack`, `Last Called`, `Last Used`), `Dwell Time`, `Dropout Delay`
(0.1 to 4.9 seconds), `Look Back Time A`, `Look Back Time B` (0.5 to 4.9 seconds), all on a 0.1 s grid.
Channels that are not rewritten by `--channels` keep their scan list; when `--scanlists` replaces the lists, they are
pointed at the list of the same name, or at None with a warning when the name is gone.

### settings.json

A flat JSON object `{"group.field": value}`. Groups are `optional` (general, display, key, GPS, roaming and power
settings), `aprs` and `master_id` (`master_id.used`: use the Master ID on every digital channel instead of the
channel's radio ID). `gps.power`, `gps.positioning`, `gps.interval`, `gps.mode`, `gps.roaming`, `gps.time_zone`,
`gps.distance_unit`, `gps.startup_test`, `gps.template_information` and `gps.information_char` are other names for the
`optional.gps_*`, `optional.ranging_interval`, `optional.time_zone` and `optional.distance_unit` fields; naming a field
twice is an error.

- Every key is listed by `anytone-cli dryrun file.atd --fields` as `field setting key=value`; an unknown key prints the
  valid keys of its group.
- A number is the stored value, a boolean is 0/1, a string is text. Text fields have the radio's width: `aprs.to_call`
  and `aprs.your_call` 6 bytes, `aprs.sending_text` 60, `aprs.digipeater_path` 56, `optional.gps_information_char` 32,
  `optional.poweron_password_char` 8, `optional.poweron_display_1` and `_2` 14 ASCII characters, `aprs.aprs_symbol`
  and `aprs.map_icon` exactly one printable ASCII character. A longer text is an error.
- Named values are accepted for `optional.vf_mr_a/b` (`MEM`, `VFO`), `optional.sms_format` (`M-SMS`, `H-SMS`,
  `DMR Standard`, `Customer DMR`), `optional.gps_mode` (`GPS`, `BDS`, `GPS+BDS`, `GLONASS`, `GPS+GLON`, `BDS+GLON`,
  `ALL`), `optional.auto_roaming_start_condition` (`Fixed Time`, `Out Of Range`),
  `optional.repeater_out_of_range_notify` (`Off`, `Bell`, `Voice`), `optional.distance_unit` (`Metric`,
  `Inch System`), `optional.poweron_interface` (`Default Interface`, `Custom Char`, `Custom Picture`) and
  `aprs.digital_report_call_type_1` to `_8` (`Private Call`, `Group Call`, `All Call`). `On` and `Off` are accepted
  for numeric fields.
- By name: `optional.startup_zone_a/b`, `optional.mem_zone_a/b` and `optional.priority_zone_a/b` take a zone name
  (`Off` for no priority zone); `optional.startup_channel_a/b` a member of the start-up zone set in the same file or
  already in the codeplug; `optional.roaming_zone` a roaming zone name; `aprs.digital_report_channel_1` to `_8` a
  channel name or `Current Channel`. `aprs.digital_report_slot_1` to `_8` is 0 (the channel's slot), 1 or 2 and
  `aprs.digital_report_tg_1` to `_8` a DMR ID.
- A numeric zone value is the stored one: the zone id (0 is the first zone) for start-up and memory zones, zone id + 1
  for priority zones (0 is off).

`build` prints every applied setting as `setting key: old -> new`.

## Generating channels from a short spec

`tools/make_codeplug_csv.py spec.json outdir` writes `channels.csv`, `zones.csv` and `scanlists.csv` from a JSON list of
channels (name, frequencies, tones, zone, scan list, DMR talkgroup, radio ID); the format and its limits are in the
header of the script. Zones and scan lists reference channels by name and frequency, so the order of the channels does
not matter.

## Tests

`tests/cli_roundtrip/run.sh <anytone-cli>` (registered as the ctest `cli_roundtrip`) builds a codeplug with every
flag, encodes it into an in-memory radio image, decodes it and compares every field; it reads bytes of the image
where the layout is known, sets every settings key, and checks that each refusal above happens without a port being
opened (the port argument is a path that does not exist). The tests do not cover communication with a real radio:
`read`, `peek` and `write` use the desktop application's serial code unchanged.
