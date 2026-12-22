# Firmware image identity

From `firmware/`, run `python3 tests/firmware_images_test.py` without ESP-IDF or
a connected device. These checks reject an old merged image even when its
application descriptor timestamp is identical, cover truncation and partition
offset errors, and preserve distinct release copies for incremental builds.

## Calendar navigation, settings focus, help and compressed fonts

From `firmware/`, compile the real renderers and font decoder with lightweight
clock/settings stubs. macOS uses `-Wl,-dead_strip`; on Linux substitute
`-Wl,--gc-sections`.

```sh
c++ -std=c++20 -fsanitize=address,undefined -pthread \
  -ffunction-sections -fdata-sections -Wl,-dead_strip \
  -I tests/host_ui -I main -I main/rawdraw -I main/common \
  -I main/components/78__xiaozhi-fonts/include \
  tests/ui_navigation_test.cc tests/ui_font_asset.S \
  main/ui/renderers/rawdraw/calendar_renderer.cc main/ui/renderers/rawdraw/ap_transfer_renderer.cc \
  main/ui/renderers/rawdraw/planner_view.cc \
  main/ui/renderers/rawdraw/settings_renderer.cc \
  main/rawdraw/rawdraw.cc main/rawdraw/planner_font.cc \
  main/rawdraw/layout_utils.cc main/rawdraw/theme.cc \
  main/rawdraw/components/calendar.cc main/common/planner.cc main/common/calendar_bulletin.cc \
  -o /tmp/note4c_ui_test
/tmp/note4c_ui_test
```

Coverage includes all 21,824 glyphs, day/week/month selection and completion,
in-place checks and undo through fast redraws, newest-first settlement at color recovery,
and overdue completions crossing week and month boundaries,
cross-day deduplication, unfocused page entry, long-UP deselection and return to today, idle
ending date browsing while keeping the date turned to, page changes (flips, views, results) versus
differential cursor moves, voice results returning to the browsed date,
deadline extension, disappearing tasks, empty lists, the evening next-day section (time order,
no duplicate of a range across midnight, the cursor kept to today's rows, the redraw deadline at the
chosen minute), settings focus, help rendering and
single / grouped reminders with long titles and cross-year end times. Month grids cover
four to six weeks, centered single- and double-digit dates, the 9-to-9+ count
threshold, highlighted dates and both display palettes.

## Repacked Source Han fonts

The firmware compiles the two Source Han faces from `pack_font.py`'s repacked
copy of the lv_font_conv sources in `main/components/78__xiaozhi-fonts/src/`.
From `firmware/`, compare them through LVGL's own `lv_font_fmt_txt.c` for every
code point up to U+10FFFF: the glyph descriptor, every pixel of the raw bitmap
rawdraw draws, and the A8 buffer an LVGL label would get. macOS uses
`-Wl,-dead_strip`; on Linux substitute `-Wl,--gc-sections`.

```sh
L=managed_components/lvgl__lvgl F=main/components/78__xiaozhi-fonts O=/tmp/note4c_font
mkdir -p $O
python3 $F/pack_font.py $F/src/SourceHanSansSC_Medium_slim.c $O/medium.c
python3 $F/pack_font.py $F/src/SourceHanSansSC_Regular_slim.c $O/regular.c
set -- -ffunction-sections -fdata-sections -DLV_CONF_SKIP -DLV_FONT_FMT_TXT_LARGE=1 -DLV_USE_LOG=0 \
  -DLV_LVGL_H_INCLUDE_SIMPLE -I $L -I $L/src -I $F/src -fsanitize=address,undefined
cc "$@" -c $L/src/font/lv_font_fmt_txt.c -o $O/fmt_txt.o
cc "$@" -c $L/src/misc/lv_utils.c -o $O/utils.o
cc "$@" -DSourceHanSansSC_Medium_slim=source_medium -c $F/src/SourceHanSansSC_Medium_slim.c -o $O/src_medium.o
cc "$@" -DSourceHanSansSC_Regular_slim=source_regular -c $F/src/SourceHanSansSC_Regular_slim.c -o $O/src_regular.o
cc "$@" -c $O/medium.c -o $O/medium.o
cc "$@" -c $O/regular.c -o $O/regular.o
c++ -std=c++20 -Wall -Wextra "$@" -Wl,-dead_strip tests/packed_font_test.cc $F/src/packed_font.cc \
  $O/fmt_txt.o $O/utils.o $O/src_medium.o $O/src_regular.o $O/medium.o $O/regular.o -o $O/packed_font_test
$O/packed_font_test
```

## Outlook calendar snapshots

From `firmware/`, exercise the Graph page reader, all-day source dates, fixed-offset display, exclusive midnight ends, calendar and occurrence pagination, subscription filtering and range changes, read compatibility for legacy checklist categories, rejection of category writes, cache preservation on incomplete results, and round-tripping pending calendar edits with their transaction IDs and ETags. The UI test above also exercises an event and a local task with the same numeric ID.

```sh
cc -fsanitize=address,undefined -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/note4c_outlook_json.o
c++ -std=c++20 -fsanitize=address,undefined -I main -I managed_components/espressif__cjson/cJSON \
  tests/outlook_calendar_test.cc main/common/outlook_calendar.cc main/common/planner.cc \
  /tmp/note4c_outlook_json.o -o /tmp/note4c_outlook_test
/tmp/note4c_outlook_test
```

## Official todo synchronization

Run from `firmware/` using the cJSON object from the Outlook test above. The simulated service loses both a successful create response and a completion response. The test verifies reconciliation, account scope, edits in both directions, deletions, calendar reminder updates and suppression after removal.

```sh
c++ -std=c++20 -fsanitize=address,undefined -pthread '-DPLANNER_DIRECTORY="."' \
  -I main -I managed_components/espressif__cjson/cJSON tests/official_todos_test.cc \
  main/common/official_todos.cc main/common/planner.cc main/common/planner_store.cc \
  /tmp/note4c_outlook_json.o -o /tmp/note4c_official_test
/tmp/note4c_official_test
```

## Public calendar data

The 2026 annual tables are stable fixtures. The second run reads the persisted cache from the first run. Run from `firmware/` after building the cJSON object above.

```sh
cache_dir=$(mktemp -d)
curl -fsSL https://www.hko.gov.hk/tc/gts/time/calendar/text/files/T2026c.txt -o "$cache_dir/lunar.txt"
curl -fsSL https://raw.githubusercontent.com/NateScarlet/holiday-cn/master/2026.json -o "$cache_dir/holidays.json"
c++ -std=c++20 -fsanitize=address,undefined '-DALMANAC_DIRECTORY="."' -I main -I managed_components/espressif__cjson/cJSON \
  tests/almanac_test.cc main/common/almanac.cc main/common/planner.cc \
  /tmp/note4c_outlook_json.o -o /tmp/note4c_almanac_test
(cd "$cache_dir" && /tmp/note4c_almanac_test lunar.txt holidays.json && /tmp/note4c_almanac_test lunar.txt holidays.json)
```

The firmware ships a read-only 2026–2027 snapshot. To reproduce it, compile `scripts/build_almanac_snapshot.cc` in place of `tests/almanac_test.cc` in the command above. The generator accepts one triple per year. Supply the HKO annual text and the corresponding holiday-cn JSON, then redirect the output to `main/assets/almanac/annual.inc`. Both the generator and the device use the same parsers. The HKO text stores lunar dates and all 24 solar terms. Each holiday JSON links to the State Council notice in its `papers` field.

## Quiet speech and voice retries

Run from `firmware/`. The signal checks cover 16 kHz PCM, startup offsets, short knocks,
steady noise, low-frequency interference, marginal audio passed through unchanged,
gain limits and clipping. The worker uses a private planner directory, simulated
audio and service replies, and a manually advanced task queue. It checks that a
retry preserves the recording ID, reuses a successful transcript and cannot
delete, complete or reopen a task. No hardware or network access is required.

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I main tests/voice_input_test.cc -o /tmp/note4c_input
/tmp/note4c_input
cc -fsanitize=address,undefined -c managed_components/espressif__cjson/cJSON/cJSON.c \
  -o /tmp/note4c_worker_json.o
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread '-DPLANNER_DIRECTORY="."' \
  -I tests/host_voice -I tests/host_storage -I tests/host_ui -I tests/stubs -I main \
  -I managed_components/espressif__cjson/cJSON tests/voice_memos_test.cc \
  main/common/voice_memos.cc main/common/voice_contract.cc main/common/planner.cc \
  main/common/planner_store.cc /tmp/note4c_worker_json.o -o /tmp/note4c_voice_worker
/tmp/note4c_voice_worker
```

## Recording and reminder cue PCM

From `firmware/`, run the waveform checks without ESP-IDF:

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I main tests/recording_cue_test.cc -o /tmp/note4c_cue_test
/tmp/note4c_cue_test
```

These cover all 16 combinations of calendar and to-do sound settings, the soft
120 ms recording cues, peak level, note order and silence between the two
motifs in the 340 ms reminder.

On the board, record once with only calendar sounds enabled, then once with
only to-do sounds enabled. Check for an ascending pair at the start, a
descending pair on release, and one LED pulse at each boundary. Repeat with
both categories set to Silent or Off and check for the two LED pulses alone.
Verify the first note after the amplifier has been idle. A 120 ms cue can
finish while the amplifier is still starting even when every I2S write succeeds.

# Wi-Fi provisioning regression checks

From `firmware/`, run the host tests without ESP-IDF:

```sh
c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I main/components/78__esp-wifi-connect/include \
  tests/wifi_provisioning_test.cc -o /tmp/wifi_provisioning_test
/tmp/wifi_provisioning_test
```

To include JSON round-trip tests after dependencies have been downloaded:

```sh
cc -fsanitize=address,undefined \
  -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/wifi_cjson.o
c++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -DWIFI_TEST_JSON -I managed_components/espressif__cjson/cJSON \
  -I main/components/78__esp-wifi-connect/include \
  tests/wifi_provisioning_test.cc /tmp/wifi_cjson.o -o /tmp/wifi_provisioning_test
/tmp/wifi_provisioning_test
```

Coverage: full-width 32-byte SSIDs and 64-digit hexadecimal PSKs, UTF-8 names,
open networks, invalid credential lengths, fragmented HTTP bodies, receive
errors, and JSON escaping for quotes, backslashes and long names. It also
drives `provisioning::Tracker` (`provision_state.h`), the asynchronous
credential test behind `/submit` and `/provision_status`: a submit while a test
runs is refused, a failed attempt can be retried, results of an earlier attempt
or portal session are dropped, and the portal is left exactly once, by the
success page or the fallback only after the credentials were saved, never by a
late exit from an earlier session.

Hardware validation remains required: provision on a 2.4 GHz network, reboot
and reconnect, retry after a wrong password, test a slow DHCP server, and
verify that credentials survive reboot. Provision once through a router on a
channel other than the hotspot's (the hotspot follows the router there) and
check that the phone reaches the success page and the device leaves setup by
itself, within 15 s even if the phone dropped off the hotspot. The device obtains the household
address and gateway via DHCP; the router need not use `192.168.0.1`.
The configuration hotspot uses `192.168.4.1`; same-subnet AP/STA conflicts
and WPA3/router-specific compatibility are not addressed by these tests.

## Planner regression checks

From `firmware/`, build the calendar and storage tests with C++20. Each test
uses a private temporary directory and restarts the in-memory store between
persistence checks.

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DPLANNER_DIRECTORY='"."' -I main tests/planner_test.cc \
  main/common/planner.cc main/common/planner_store.cc -o /tmp/note4c_planner_test
/tmp/note4c_planner_test
```

## Recordings and tasks created from voice memos

The planner command above includes a fixed PLN1 snapshot created in the old
format. It checks the original IDs, dates, titles and completion flags, then
reopens the migrated PLN2 file. It also replays a memo confirmation after a
lost acknowledgement, edits the resulting task through the browser data model
and checks that the edited task keeps its original memo association.

From `firmware/`, run the recording store tests with the managed cJSON source
installed by ESP-IDF. The test uses its own temporary directory and synthetic
16 kHz mono PCM.

```sh
# Build the same Opus component for the host outside the source tree.
opus_dir=$(mktemp -d)
cp -R managed_components/78__esp-opus/. "$opus_dir/"
make -C "$opus_dir" -f Makefile.unix -j4 libopus.a FIXED_POINT=1 'CINCLUDES=. include silk celt silk/fixed'
cc -fsanitize=address,undefined \
  -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/note4c_store_cjson.o
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DVOICE_DIRECTORY='"."' -I main -I "$opus_dir/include" -I managed_components/espressif__cjson/cJSON \
  tests/voice_store_test.cc main/common/voice_store.cc main/common/voice_contract.cc \
  main/common/planner.cc /tmp/note4c_store_cjson.o "$opus_dir/libopus.a" -o /tmp/note4c_voice_store_test
/tmp/note4c_voice_store_test
```

The recording checks cover WAV headers and PCM bytes after reopening,
recording length and count limits, concurrent scans and writes, transcript
retry, publication of a standalone transcript before removing the WAV, recovery
from a bad WAV or transcript, filesystem read errors, removal
after an interrupted delete and preservation of unrelated files.

## Voice provider contract

From `firmware/`, use the cJSON object built in the recording-store command above.

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I main -I managed_components/espressif__cjson/cJSON tests/voice_contract_test.cc \
  main/common/voice_contract.cc main/common/planner.cc /tmp/note4c_store_cjson.o \
  -o /tmp/note4c_voice_contract_test
/tmp/note4c_voice_contract_test

c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I tests/host_storage -I main -I managed_components/espressif__cjson/cJSON tests/voice_settings_test.cc \
  main/common/voice_settings.cc main/common/voice_contract.cc main/common/planner.cc /tmp/note4c_store_cjson.o \
  -o /tmp/note4c_voice_settings_test
/tmp/note4c_voice_settings_test

c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I tests/host_http -I tests/host_storage -I tests/stubs -I main -I managed_components/espressif__cjson/cJSON \
  tests/voice_http_test.cc main/common/voice_provider.cc main/common/voice_contract.cc \
  main/common/planner.cc main/common/time_zone.cc /tmp/note4c_store_cjson.o -o /tmp/note4c_voice_http_test
/tmp/note4c_voice_http_test
```

The NVS test reads versions 1 through 4 and checks that endpoints, key associations and cache hours survive the upgrade. It also round-trips mixed protocols and rejects truncated settings.

The contract tests check the completion envelope, UTF-8, JSON types and duplicate
keys, interval boundaries, all-or-nothing batch parsing, civil dates and times,
audio headers, and provider configuration. To exercise
the same protocol on a device, run `tests/voice_mock_server.py` on a computer
using the [local mock walkthrough](../../docs/deepseek-voice-memos.md#用本地模拟服务验证).

## Reminder scheduling and cache

From `firmware/`, run the cross-year, overlapping reminders, cache priority,
capacity, corruption and G.711 audio checks in a private temporary directory.

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DREMINDER_DIRECTORY='"."' -I main tests/reminder_test.cc \
  main/common/reminder_schedule.cc main/common/reminder_cache.cc main/common/planner.cc \
  main/common/time_zone.cc \
  -o /tmp/note4c_reminder_test
/tmp/note4c_reminder_test
```

## Timed reminders and offline audio

From `firmware/`, run the deadline, PCM companding and flash-cache checks.

```sh
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DREMINDER_DIRECTORY='"."' -I main tests/reminder_test.cc main/common/planner.cc \
  main/common/reminder_schedule.cc main/common/reminder_cache.cc main/common/time_zone.cc \
  -o /tmp/note4c_reminder_test
/tmp/note4c_reminder_test
```

The reminder screen tests cover the 10-second to 10-minute presets, button cycling, migration of retired settings, and indefinite hold. A short dwell may expire during a native-colour waveform. The tests check that the notice stays active through that waveform and that a newer alert gets its own timer. The browser suite checks all eight labels and saves and reloads each choice, including a retry after a failed write.

The fixture covers a cross-year overnight event containing two simultaneous
point reminders, the 24-hour prefetch boundary, the late-delivery limit, silent
all-day and completed items, file quotas and offline audio integrity.

## Calendar and reminder provider selection

The service suite uses the ESP application's actual CalDAV codec, Dida adapter and planner store. It checks namespaced account switches, explicit copy, Dida create recovery without user-visible tags, preservation of user labels, offline completion, date conversion, malformed responses, local retention and remote deletion. Run from `firmware/` with the host Expat development library installed.

```sh
cc -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/n4-agenda-json.o
c++ -std=c++20 -fsanitize=address,undefined -pthread -DPLANNER_DIRECTORY='"."' \
  -I main -I managed_components/espressif__cjson/cJSON tests/agenda_services_test.cc \
  main/common/agenda_remote.cc main/common/dav_codec.cc main/common/planner_store.cc \
  main/common/planner.cc main/common/official_todos.cc /tmp/n4-agenda-json.o -lexpat -o /tmp/n4-agenda-test
/tmp/n4-agenda-test
```

The Dida fixture covers server-assigned IDs, a lost create response, a failed ID lookup, multiple candidates, and later items in the same queue. It also covers completion readback, remote rescheduling and soft-deleted tasks. Its fake service keeps only `dueDate`, like a free account: a range is sent as its start with an on-time reminder and its end as the last line of the notes (the official service's syntax), an end changed in those notes on a phone comes back, an end point left by earlier firmware moves to the start without undoing a title changed on the phone, and with the membership option a range is written whole -- or, when the account still collapses it, moved to its start at once.

### Independent migration of existing items

Run from the firmware directory. This checks all four selections, legacy calendar intervals, independent destinations after reboot and atomic handling of a full store.

```sh
c++ -std=c++20 -pthread -DPLANNER_DIRECTORY='"."' -I main tests/agenda_migration_test.cc main/common/planner.cc main/common/planner_store.cc -o /tmp/note4c-migration
/tmp/note4c-migration
```

### Web management session

```sh
c++ -std=c++20 -pthread -I main -I tests/stubs tests/management_session_test.cc main/common/management_session.cc -o /tmp/note4c-session
/tmp/note4c-session
```

## Gallery web management

Run `CHROME=/path/to/chrome node firmware/tests/gallery_web_test.mjs` from the repository root with Node 20 or newer. The test launches an isolated browser profile, serves the embedded page and shared management client on loopback, and uses disposable photos. To test another browser, run the script with `--serve` and open the printed URL. The suite checks preview conversion for both formats, draft group moves, undo, stale snapshots, batch deletion, retries, slideshow settings, voice protocol selection and ending management from the home page.

## Interrupted writes, HTTP reads and Wi-Fi profile recovery

Run from `firmware/` on macOS. The storage fixtures use temporary photos and a
simulated NVS. Photo tests stop a child process between journal and file renames,
then reopen the same directory. The HTTP fixture controls the response body,
elapsed time and storage failure independently. These suites run offline.

```bash
cc -fsanitize=address,undefined -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/note4-audit-json.o

c++ -std=c++20 -fsanitize=address,undefined -DPHOTO_DIRECTORY='"."' \
  -I tests/host_storage -I main -I managed_components/espressif__cjson/cJSON \
  tests/photo_storage_test.cc main/settings.cc /tmp/note4-audit-json.o -o /tmp/note4-photos
/tmp/note4-photos

c++ -std=c++20 -fsanitize=address,undefined -pthread \
  -I tests/host_storage -I main/components/78__esp-wifi-connect/include \
  tests/wifi_saved_list_test.cc main/components/78__esp-wifi-connect/ssid_manager.cc \
  -o /tmp/note4-networks
/tmp/note4-networks

c++ -std=c++20 -fsanitize=address,undefined -ffunction-sections -fdata-sections -Wl,-dead_strip \
  -I tests/host_http -I tests/host_storage -I main -I managed_components/espressif__cjson/cJSON \
  tests/http_cache_test.cc main/common/holiday_fetcher.cc main/common/planner.cc \
  /tmp/note4-audit-json.o -o /tmp/note4-http-cache
/tmp/note4-http-cache
```
