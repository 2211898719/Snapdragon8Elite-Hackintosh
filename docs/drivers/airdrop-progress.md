# AirDrop receive progress

An incoming Finder item can stay at zero bytes while the sharing service
writes to a temporary location. Foundation publishes progress for the final
URL. The publisher may omit the file kind and operation kind.

Build on Linux with MACOS_SDK, DARWIN_CLANG and DARWIN_LLD set to the
SDK, cross compiler and Mach-O linker. No daemon or login item is added.

```sh
bash tooling/linux/build-device-checks.sh progress
```

Open `out/device-checks/Piano AirDrop Progress.app` on an Apple silicon Mac,
or the bundle under `out/device-checks/arm64e` on the tablet. Before the
transfer, choose the receiving folder. During a transfer you can also
choose the specific file, including a zero-byte placeholder. The menu bar
shows the current percentage and a smoothed speed. Open its menu for both
MB/s and Mb/s. Quit the app to stop observing the selected URL.

The command line probe also accepts `--menu [FILE_OR_FOLDER]`. With a file
argument or `--folder DIR` it polls ten times at half-second intervals.
It reports only counts and status. It neither opens file contents nor
changes the transfer.
If more than one progress object applies, the menu waits for a unique one.
A paused or cancelled operation has no current speed. Four seconds without
changes should leave the display waiting for more data.

Folder mode subscribes to Foundation publishers for direct children of
the chosen directory. It never lists the directory or prints names. Some
Foundation proxies expose the file URL only in `NSProgressFileURLKey`.
Check the URL against the selected directory, require a regular file and
exclude explicit upload, copy and other unrelated operation types. An
untyped publisher with an empty placeholder can be shown, but its units
and source are unconfirmed. In this mode speed is an estimate assuming
byte counts. A folder event alone cannot identify an AirDrop transfer.

The folder probe was exercised on an Apple silicon Mac and on the
16 GB tablet using a local Foundation publisher, with the file remaining
empty. Both machines observed ten distinct counts for a receiving
publisher and ten for an untyped publisher. Neither reported samples
for an upload, a copy or a nested file. Both also displayed increasing
counts when subscribed to the exact file. These tests covered the
command line subscriber with synthetic events. The two
[verified system transfers](wireless-validation.md) predate folder mode.

Size confirmation requires a regular file with the expected length. This
does not prove integrity. For benchmarking use a unique test file, verify
its complete SHA-256 on both machines, and use exactly one matching sender
UPLOAD interval. Report any selection delay, receiver acknowledgement and
queue drops separately. The Network.framework peer test exercises the
wireless link and has no AirDrop result.

For packet size comparisons the optional last argument of
`piano-awdl-check tx|rx|serve|get localIPv6 peerIPv6 port MiB [mss-bytes]`
requests a TCP maximum segment size from 512 to 1424 bytes. Use the same
value at both ends and leave it out for the normal baseline. This affects
only those test connections. The OS can clamp a request. Compare delivered
bytes with the delta in driver data frames before attributing a throughput
change to segment size. The ratio includes control frames and retransmits.
The sender and receiver must both finish successfully. Check station
reachability after the direct link has closed.

The default connection deadline is 32 seconds below 16 MiB, otherwise
28 seconds plus 2 seconds per MiB. For a slow reference link, record the
original timeout and repeat with `PIANO_AWDL_CHECK_TIMEOUT` set to the
same decimal number of seconds on both endpoints. The tool prints the
chosen value and rejects values below the default or above 300. Keep
the peer service active for the full test. This leaves the measured
data interval and end-to-end verification unchanged.

To measure setup, set `PIANO_AWDL_CHECK_REPORT=1` on both endpoints.
The connection line separates listener wait from the interval between
attaching a connection and reaching the ready state. The establishment
report includes the TCP handshake in milliseconds. On the listening
side the handshake can already be over at attach time. Compare the
client values. The transport line includes retransmitted, duplicate
and out-of-order byte counts for this connection only. Treat unavailable
reports as missing data. Transport counters can differ from the verified
application payload. Neither setup nor the final one-second report
collection limit is part of the measured payload interval.

## Receive experiments

The optional `machdep.piano_wifi_awdl_rx_filter` trial starts at zero.
Only set it with the interface, monitor, queues and peer fully idle.
The low two bits select the original host subscription, no data logging,
management actions only, or the original station subscription. Bit 2
omits monitor data logging. Bit 3 omits the promiscuous scan flag.
Bit 4 tests a VHT capabilities element on 5 GHz social channels with
automatic streams, two chains, a 64 KiB aggregate and the required radio
capabilities. This element uses only spare space after caller services.
`vht_built` counts constructed frames, including those that may never
reach the peer. Compare the received PHY counters and verified bytes.
An advertised capability does not establish a negotiated rate. Restore
zero after each trial and check station connectivity immediately and
after the direct peer has gone away.

Bit 5 tests the same per-radio HTT selection without creating the monitor
interface. Bit 6 restricts monitor status to management actions and
also omits its data logging. `mon_cfg` gives monitor creation, HTT
selection, restoration and failed command counts. Check all four deltas
and the station receive counters before accepting a result. The peer
and radio still need the usual lifecycle for discovery and payloads.

## Device check

Use a temporary regular file that stays empty. In a second process publish
a Foundation progress object for that URL, increase the completed count,
then cancel it. Check for one publisher, distinct increasing observations
and an initial and final size of zero. On the 16 GB tablet and on the host
this test produced ten distinct readings on each device. A system AirDrop
sample also showed increasing progress with a zero-byte placeholder and
both kind indicators absent.

## Station reception after discovery

Station unicast can arrive through the monitor RXDMA path without going
through the usual station reorder queue. Compare the station ring entry
count, successful reinjections and actual reachability after discovery
stops. A station which still reports association can lose unicast.

The optional bit 7 of the idle receive trial requests a fresh station
reorder descriptor after the monitor closes. Require all initial station
queues, a matching mapped access point and at least 512 forward QoS frames
on the affected TID. Keep the negotiated block-ack window. A queue without
an agreement must retain its original window of one. Use fresh memory
from the station pool, without wrapping it. A new agreement or association
discards the observation. This trial starts disabled. The five values in
`sta_queues` count matching frames, eligible queues, commands sent and
commands refused, followed by the last mask of eligible TIDs. Sending a
command does not establish that the station can receive packets. Test
both the gateway and the computer again after the monitor has stopped.
The three `sta_gap` values give the busiest queue's packet count,
sequence span modulo 4096 and actual window. A test at a window of 256
does not cover the window of one.

Bits 8 and 9 independently omit the filter-pass or monitor-direct action
subscriptions. Bit 10 omits host action logging. Keep the monitor-other
subscription for discovery. The combination 176 uses bits 4, 5 and 7.
