# Wi-Fi usage source

The firmware can read usage from your own server over Wi-Fi, next to the
desktop app's Bluetooth link. The board joins the network and polls a URL
every 60 s. The app's numbers win while it keeps sending them. The meters
switch to the server's once the app disconnects or hasn't sent usage for 90 s,
which also covers a computer that holds only the keyboard link.

Boards: `waveshare_amoled_216`. The others don't link the Wi-Fi libraries.

## Set up

```bash
cp firmware/src/secrets.example.h firmware/src/secrets.h   # gitignored
# fill in the network, the password and the URL, then flash
pio run -d firmware -e waveshare_amoled_216 -t upload
```

The first boot saves the values to NVS, and the firmware reads them from
there. Later builds without `secrets.h` keep them, and a build with a changed
`secrets.h` replaces them (an empty network name in it clears them). A
`firmware.bin` built with `secrets.h` contains the password: don't share it.
The ESP32-S3 joins 2.4 GHz networks only.

`https://` URLs are checked against the public CA bundle, so a self-signed
certificate fails. `http://` works too, and sends everything unencrypted.
Redirects aren't followed.

`CLAWD_TIMEZONE` is optional: with it the board sets its clock from the network
(`pool.ntp.org`, `time.google.com`) for the [sleep screen](sleep-screen.md).

### A server on your Mac

`tools/usage_server/usage_server.py` serves this Mac's Claude Code usage. It
needs Claude Code signed in to a subscription, and nothing else to install:

```bash
/usr/bin/python3 tools/usage_server/usage_server.py once       # print the numbers
/usr/bin/python3 tools/usage_server/usage_server.py install    # run now and at every login
/usr/bin/python3 tools/usage_server/usage_server.py uninstall
```

`install` prints the URL for `secrets.h`. It uses the Mac's `.local` name, so
it survives a new IP address. The numbers come from `claude -p /usage`, which
uses no tokens and never starts a 5-hour window. They are read every 5
minutes while a window runs, else every 12. After a failed read it waits 10 to
30 minutes (30 seconds when the Mac is offline), and a reading older than 30 minutes is no longer served. The
meters go stale while the Mac sleeps.

Anyone on the same network can read the percentages and reset times. Nothing
else is served.

`install` copies the script to `~/Library/Application Support`, so run it
again after an update. An account without a 5-hour limit shows the session at
0 %, and spend-limited accounts aren't supported.

### A server on the internet

The same program runs on a Linux server with Docker, so the board works away
from home and with every computer asleep. Claude Code runs there with its own
sign-in to your account, and `/usage` covers the whole account. It needs a
reverse proxy with a public certificate, here one that runs in Docker:

```bash
cd tools/usage_server      # on the server
printf 'USAGE_KEY=%s\nPROXY_NETWORK=<its network>\n' "$(openssl rand -hex 24)" > .env
chmod 600 .env
docker compose up -d --build
docker exec -it clawdmeter-usage claude auth login    # open the link, paste the code back
docker restart clawdmeter-usage
```

Proxy a host name to `clawdmeter-usage:8787`, and set the URL to
`https://<host name>/usage.json?key=<USAGE_KEY>`. Without the right key the
answer is 404.

Claude Code sign-ins end after a while (`claude auth status --text` shows
when), and using it doesn't extend them. The board goes stale then: sign in
again with the last two commands. A token from `claude setup-token` lasts
longer, but isn't meant for reading usage. Whoever controls the server can
use the Claude account signed in there.

### Several networks

With Bluetooth off, the board offers to pick a network when it can't join a
saved one: 45 s after boot, or 3 minutes after losing the last one. Holding
the power button for 3 seconds and releasing it opens the same screen at any
time, and closes it.

1. Scan the QR code. The phone joins the board's own network
   (`Clawdmeter-…`, a new password on every boot).
2. Pick a network on the page that opens (else open `http://192.168.4.1`) and
   type its password. Closing the screen while it is joining cancels.

The last three networks picked this way are kept in NVS and tried first. A
network that isn't there yet is kept too, so a phone's own hotspot can be
typed in first and turned on after (2.4 GHz: "Maximize Compatibility" on an
iPhone). While nobody uses the page, the board looks for its saved networks
every minute. Networks with a sign-in page of their own don't work.

![The Wi-Fi setup screen, in the simulator](images/wifi-setup-sim.png)

A picked network with the same name as one in `secrets.h` doesn't replace it:
the board tries both passwords.

`secrets.h` can name two more networks (`CLAWD_WIFI_SSID_2` and `_3`). An
empty network name in `CLAWD_WIFI_SSID` clears the picked ones as well.

### Without Bluetooth

`#define CLAWD_BLUETOOTH 0` in `secrets.h` leaves Bluetooth off: the board
never advertises, and the server is its only source. Everything the desktop
app does over Bluetooth is gone with it: settings from the app, alerts and
Clawd's reactions to hook events, the clock, the button shortcuts, firmware
updates over Bluetooth. In exchange the left button can
[ask Claude out loud](voice.md). The setting is saved to NVS with the network. It is
ignored while the network name or the URL is empty, so the board always has a
source. Set it back to 1 and flash over USB to get Bluetooth back; the pairing
is kept.

## The reply

`200` with one JSON object, under 2 KB:

```json
{"session_pct":42,"weekly_pct":63,"session_reset_min":95,"weekly_reset_hours":51,"updated":"2026-01-31T12:00:00Z"}
```

| Key | Meaning |
| --- | --- |
| `session_pct`, `weekly_pct` | Required numbers, 0 or more. Without a usable one the reply is an error: no data is never shown as 0 % |
| `session_reset_min` | Minutes until the session reset. Absent, null or negative: unknown |
| `weekly_reset_hours` | Hours until the weekly reset, fractions allowed. The same |
| `updated` | When the server read the numbers. The same value as last time marks the reply as a repeat, which Clawd's usage rate skips |

To try it without a server, serve a file from an otherwise empty folder:

```bash
mkdir -p /tmp/usage && cd /tmp/usage
echo '{"session_pct":42,"weekly_pct":63,"session_reset_min":95,"weekly_reset_hours":51,"updated":"1"}' > usage.json
python3 -m http.server 8000      # URL: http://<this computer's IP>:8000/usage.json
```

## When it fails

A failed poll is retried after 10 s, three times, then every 60 s. The last
numbers stay on screen and dim after 90 s without a good reply ("Stale").
Until the first good reply the pairing hint shows, as without Wi-Fi. A server
that keeps repeating an old reading still counts as good: the age of
`updated` isn't checked.

![Live, stale and recovered meters on an AMOLED-2.16](images/wifi-source-amoled-216.png)

The serial monitor logs each poll and the free heap once both radios are up.
The serial command `wifi` prints the state as JSON: signal, last HTTP status
and error, seconds since the last good reply (`age_s`), and free memory.

On an AMOLED-2.16 about 75 KB of internal RAM stays free with both radios up.
That needs LVGL's 64 KB heap in PSRAM (`LV_MEM_POOL_ALLOC` in the board's
env): with it in internal RAM 15 KB is left, and as little as 3 KB while
joining. With Bluetooth off, about 143 KB stays free.

## Code

`wifi_source.h` is the interface, with weak no-ops in
`wifi_source_default.cpp`. The implementation is in the board's folder, so
only that board links the Wi-Fi libraries. `wifi_payload.cpp` maps the reply
onto `UsageData` (native test `test_wifi_payload`), and `on_usage()` in
`main.cpp` handles it like a Bluetooth payload.
