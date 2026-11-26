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
errors, and JSON escaping for quotes, backslashes and long names.

Hardware validation remains required: provision on a 2.4 GHz network, reboot
and reconnect, retry after a wrong password, test a slow DHCP server, and
verify that credentials survive reboot. The device obtains the household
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
cc -fsanitize=address,undefined \
  -c managed_components/espressif__cjson/cJSON/cJSON.c -o /tmp/note4c_store_cjson.o
c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread \
  -DVOICE_DIRECTORY='"."' -I main -I managed_components/espressif__cjson/cJSON \
  tests/voice_store_test.cc main/common/voice_store.cc main/common/voice_contract.cc \
  main/common/planner.cc /tmp/note4c_store_cjson.o -o /tmp/note4c_voice_store_test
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
```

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

The fixture covers a cross-year overnight event containing two simultaneous
point reminders, the 24-hour prefetch boundary, the late-delivery limit, silent
all-day and completed items, file quotas and offline audio integrity.
