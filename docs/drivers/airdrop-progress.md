# AirDrop receive progress

An incoming Finder item can stay at zero bytes while the sharing service
writes to a temporary location. Foundation publishes progress for the final
URL. The publisher may omit the file kind and operation kind.

Build on Linux with the SDK and cross toolchain from the device checks.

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

The driver reports `opens` as an activation counter followed by received
neighbor solicitations, queued neighbor advertisements, received SYNs,
queued SYN-ACKs, posted SYN-ACKs and successful and failed radio events
for those replies. `open_ms` gives the current tick followed by the first
tick for each of those seven events. Ticks start at one on interface
enable. Zero means unobserved. Compare differences within a single
activation only. These counters classify plain IPv6 headers and carry
no addresses or ports. Multiple clients contribute to the same counts.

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

## Selected transmit checks

The driver can test consecutive TCP segments inside one QoS A-MSDU. The original
packets remain in the queue until a matching firmware completion and a
reverse cumulative TCP acknowledgement for the entire group arrive. An
unconfirmed group expires within 150 ms and releases the originals for
normal transmission. This never replays an aggregate as one packet.

The controls below start disabled. They share one state machine and
require the running automatic stream to have an idle, mapped, synchronized
peer with matching link-local addresses and no TX block-ack agreement.
Only test a fresh connection between the two test endpoints. Keep their
addresses and port out of logs. The low 48 bits specify the current
peer interface address in network byte order. For pairs, bits 48 through 61 hold
the selected local ephemeral port minus 49151, from 1 to 16383. Keep
bit 63 clear. Set bit 62 only for the extended test.

* `machdep.piano_wifi_awdl_pair_trial` checks one pair. The standard
  limit is 1542 bytes. The extended check allows two full segments, up
  to 3088 bytes including encapsulation.
* `machdep.piano_wifi_awdl_pair_burst_trial` checks up to 16 pairs,
  or 4096 with bit 62 set, within 45 seconds. Each pair must complete
  before the next one starts. Both lengths of run use the extended
  capability checks, a separate DMA page and the same TCP connection.
* `machdep.piano_wifi_awdl_pair_window_trial` uses the same limits
  but allows three outstanding pairs after proving the first in isolation.
* `machdep.piano_wifi_awdl_msdu_trial` checks one frame with three to five
  segments. Bits 48 through 59 select the port offset from 1 to 4095.
  Bits 60 and 61 specify segment count minus three. Both higher bits
  must be clear. Require a single verified VHT20 peer, matching two-stream
  receive observations, bilateral extended MPDU capability, no transmit
  block-ack agreement and sufficient time on the current channel.
* `machdep.piano_wifi_awdl_msdu_window_trial` uses the same port and
  segment encoding, with bit 62 selecting 4096 frames instead of 16.
  The first group must pass both checks before a window of up to four
  frames is allowed. Each buffer has 8 KiB. If the alignment padding
  ahead of the station pool cannot hold them all, this mode is unavailable.
  The station and direct receive pools retain their original addresses.
* `machdep.piano_wifi_awdl_msdu_recovery_trial` uses that same selector.
  After 16 verified groups, a discard or missing radio ACK closes the
  window. Wait for all corresponding radio events and send the queued
  originals normally. Require an exact reverse ACK covering four or
  more fresh ordinary segments beyond the window. Verify the first new
  aggregate by itself. Stop on unknown events, missing completions or
  repeated failures before another 16 verified groups. At most eight
  such interruptions may be recovered in one run.
* `machdep.piano_wifi_awdl_msdu_guard_trial` additionally requires more
  than 20 ms on the current radio dwell and the same peer channel 20 ms
  ahead. It may use ordinary fallback for up to two TCP expirations
  within the eight interruptions, only after receiving every radio
  completion. The 150 ms deadline and original 45 s limit still apply.
* `machdep.piano_wifi_awdl_msdu_depth_trial` reduces the port index to
  the low ten bits of the high word. Bits 58 and 59 give depth minus
  five. The actual number of allocated pages must cover the depth.
* `machdep.piano_wifi_awdl_msdu_large_trial` and
  `machdep.piano_wifi_awdl_msdu_large_window_trial` select six or seven
  segments using bit 60. Bit 61 must be clear. The first control checks
  one frame. The second uses bit 62 to select 4096 or 16 and requires
  eight buffers for four isolated 16 KiB regions. Both ends must support
  the 11454-byte VHT maximum MPDU class.
* `machdep.piano_wifi_awdl_msdu_flow_trial` takes the peer with a zero
  high word. It learns one established connection after a download and
  tries one five-segment frame. `machdep.piano_wifi_awdl_msdu_contact_trial`
  accepts the same peer with high word 1 for 16 or 2 for 4096 posts.
  Continuations need fresh feedback on the current dwell.
* `machdep.piano_wifi_awdl_msdu_return_trial` selects one synchronized
  peer before the first inbound SYN in a fresh activation. Its high word
  is 1, 2 or 3 for 1, 16 or 4096 posts respectively. It requires receive
  profile 176 and may listen up to 22 seconds for an eligible return.
  No download or port selection is needed.

Read any trial control for the state. Zero means off, one armed, two awaiting
confirmation, three limit reached, four refused, five expired and six
cancelled. Seven means listening for a new mapping. Clear a non-waiting
manual result by writing zero. `tx_pair` reports
state, attempts, posts, successful completions, endpoint confirmations,
firmware failures and last MPDU length. `tx_burst` reports the limit,
fully verified groups, verified TCP payload bytes, total wait and maximum
wait in milliseconds. Check the actual verified fraction of the file.
An intact transfer can use the ordinary path for all remaining bytes.

`tx_window` gives the configured depth, peak in flight, accepted cumulative
ACK events and buffer block flag. A single cumulative ACK can cover several
frames. The waits overlap. A missing completion leaves the pages blocked
through a statistics clear until the radio resets. `tx_parts` gives the
selected segment count. `tx_msdu` gives the number of available large
buffers, selected discards, missing radio ACKs, other failures and the
subset of failures seen with a closed channel or within 14 ms of its end.
Keep these counts separate from all-traffic firmware errors.

`tx_recovery` reports enable, fallback windows, groups returned to the
ordinary path, fresh ACK proofs and actual resumptions. `tx_guard` reports
enable, TCP deadline windows and the groups in those windows. An ACK proof
does not increment the resumption count until the next aggregate posts.
An incomplete window or exhausted limit can leave the counters unequal.

## Return without an explicit port

For the first return, the new mapping must receive at least 32 pure TCP
ACKs with valid checksums on two-stream VHT20. The advertised capabilities
must match that peer. The driver uses the local TCP window record and
both addresses to learn one port pair. Before the first group it must
see at least 32 ordinary segments cumulatively acknowledged by at least
four distinct reports. For a series it also requires feedback less than
12 ms old on the same scan and dwell, with no intervening data failure.
The first group must pass both checks before another can follow.

With receive profile 176 and stream handling enabled, the separate
`machdep.piano_wifi_awdl_stream_groups` control accepts 1, 16 or 4096
while idle. It starts off. Its readback is the configured limit, while
the trial controls report the current state. It permits one eligible
flow per activation and requires an ordinary data submission on an
existing mapping. It does not initiate connections. Disable it while
idle before restoring the receive profile. The optional high word 6 or
7 requires isolated pages and both larger MPDU capabilities. Validate
the single-frame and short limits independently before a full transfer.

`tx_radio` reports the peak outstanding radio descriptors, samples,
sum and maximum completion times in microseconds. `tx_span` reports the
whole interval, union of in-flight intervals, gap count, total gap time,
longest gap and the count and total duration of gaps of 10 ms or more.
The read-only `machdep.piano_wifi_awdl_msdu_pauses` output splits the
time with no aggregate outstanding by the previous scheduler decision.
In order, `gap_us` records unclassified time, no queue, peer away,
radio off channel, short dwell tail, pending confirmation, ordinary
traffic and ready. Ignore a sample marked invalid. The five channels
after the sample count in `schedule` are 5 GHz social, station, 2.4 GHz
social, unused and other slots. These counts describe the peer plan.
They cannot establish the actual transmit rate.

For the WMI data command comparison, bit 24 of the group control
selects the data command and bits 16 through 23 specify the part count.
Counts 2 through 4 support one frame only. Counts 5 through 7 retain
the same guard conditions as the management command. This comparison
uses the existing off-channel interface and requires all eight pages.
Both command types must match their own completion event. Confirm
each smaller size separately. Leave the control at zero outside a test.

Other fields in the read-only pauses report are per activation or
selected connection. Read them before disabling the interface.

* `ordinary_ms` counts ordinary submissions before the first group,
  their lead time, ordinary submissions after the last group, their
  ending offset, a matching ACK flag and that ACK's offset. Offsets
  are in milliseconds. A zero time alone cannot prove an ACK.
* `cadence_us` gives the number and total duration of consecutive
  successful completions with another command outstanding, then counts
  below 1 ms and at least 2 ms. `stamps` gives nonzero timestamps,
  matched intervals, their timestamp sum and corresponding host sum.
* `home_class` separates unclassified, 20 MHz, operating class 128,
  classes 116 or 117, and other station-channel slots. `home` counts
  complete plans, regulatory eligibility, fresh synchronized plans,
  potential 20 MHz slots and overlapping peer-wait microseconds.
  This observation neither changes channels nor proves time saved.
* `bulk` counts queued large TCP packets and ordinary large commands
  posted, acknowledged, failed and triggering a rate pause. Retries
  count as commands. `bulk_ms` reports the first occurrence of each,
  then the first success following a failure, using activation ticks.
* `loss` splits ordinary large failures by occurrence before the first
  group, missing ACK, discard, retry, submission in the first 14 ms,
  completion near or after the end of the dwell, and a recent, older
  or absent two-stream feedback sample at submission. The final number
  is the longest run of failed ordinary large commands. The categories
  overlap except for the three feedback ages.
* `overdue` counts deadlines and describes the last window at expiry.
  It gives outstanding groups, radio commands still outstanding, and
  valid unmatched cumulative ACKs before the head, at the head, inside
  the window through its end and beyond. The last two counts are ACKs
  carrying SACK options and the smallest observed deficit in bytes
  within 8 MiB. A SACK never releases a retained original.
* `wide` counts submitted groups using the upper four AWDL sequence
  bits, crossing a 12-bit boundary and crossing the 16-bit boundary
  within a group. Only the outer Sequence Control field is 12 bits.
