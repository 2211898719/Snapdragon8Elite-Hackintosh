# Wireless validation on the 16 GB tablet

The tablet ran macOS 27.3 with a temporary 120 Hz RAM boot. All comparisons
used the same computer, tablet and access point. Speeds are decimal and
payload sizes use powers of two. Wireless traffic and background services
were uncontrolled. These measurements describe individual runs.

## System AirDrop

Use [the progress and verification procedure](airdrop-progress.md).
Each direction had exactly one matching system upload interval, a final
regular file of the right size and an identical SHA-256 on both machines.
The return transfer required selecting the receiving computer.

| Direction at `cfd3d94` | Payload | System upload | Mb/s | MB/s |
| --- | ---: | ---: | ---: | ---: |
| Computer to tablet | 32 MiB | 7.821 s | 34.322 | 4.290 |
| Tablet to computer | 8 MiB | 11.227 s | 5.977 | 0.747 |

A separate attempt reached the recipient picker but never started an
upload. No speed is reported for that attempt. A zero-length placeholder
can coexist with a nonzero progress counter. Check both the service state
and the completed file before declaring success.

## Direct wireless link

The two endpoints ran the Network.framework test on the AWDL interface.
The receiver validated the entire deterministic payload. Rates use the
sender's acknowledged transfer interval. There is no system sharing UI,
file packaging, secure transfer negotiation or destination file in this
measurement.

| Revision | Receive test | Computer to tablet, Mb/s (MB/s) | Return test | Tablet to computer, Mb/s (MB/s) |
| --- | ---: | ---: | ---: | ---: |
| `e4ca709` | 16 MiB | 6.841 (0.855) | 8 MiB | 0.290 (0.036) |
| `80b4091`, mode 176 | 64 MiB | 67.747 (8.468) | 16 MiB | 6.533 (0.817) |
| `f7366b8`, mode 242 | 64 MiB | 59.782 (7.473) | 16 MiB | 6.227 (0.778) |
| `5a256d8`, mode 176 | 64 MiB | 71.179 (8.897) | 16 MiB | 6.473 (0.809) |

The reference return transfer timed out at the default limit. The table
reports its verified repeat with a 300-second limit. The last row had
48,067 large receive frames classified as VHT. Firmware reported 11,817
successful large transmit completions without a usable rate field.
Requested rates cannot establish the actual transmit rate. No row proves
a system AirDrop result at 65 Mb/s in either direction.

## Concurrent station traffic

After sending 64 MiB to the tablet over AWDL and 4 MiB concurrently
over ordinary Wi-Fi, the station could remain associated but lose
unicast connectivity. Three trials at `d0d5786` needed reassociation.
Reassociation counts as a failed trial even if the files verified.

At `80b4091`, mode 176 used VHT20, retained monitor ring selection
without an extra monitor interface and renewed the heavily used station
receive queue on close. Five trials passed with station downloads of
4, 4, 12, 64 and 4 MiB. The last followed a timed resume. All five
submitted a queue update, kept the existing window of 256 and passed
reachability checks to the gateway and between endpoints. The one-frame
window still needs device coverage.

## Transmit aggregation

At `5a256d8`, a single A-MSDU was sent during each of five 1 MiB
return transfers. Frame lengths were 1512, 1930, 2250, 2672 and 3056
bytes. Every trial had exactly one matched successful firmware event and
an exact TCP acknowledgement for the two segments. All receive buffers
verified, the controls returned to zero and station checks passed.
The throughput rows above used ordinary transmission.

At `849277f`, the first series verified all 16 pairs. A subsequent
1 MiB return run verified 359 pairs containing 1,013,816 bytes of TCP
payload. Waiting for the individual radio and TCP confirmations took
1145 ms in total. At the same requested segment size of 1424 bytes,
ordinary transmission reached 4.944 Mb/s (0.618 MB/s), compared with
3.749 Mb/s (0.469 MB/s) for the serialized pair experiment. Both
transfers verified and station connectivity remained intact.

At `85de91f` the first 16 pairs all passed with up to three pending.
A longer 1 MiB trial had 30 pairs confirmed out of 33 posted. The
remaining three received unsuccessful radio events. The ordinary path
completed the file, with all queue and station checks passing on close.
The control had 14 unsuccessful firmware events and the test 13 across
all traffic. Only 84,720 payload bytes had both confirmations inside an
aggregate. This run failed the series test.

At `593d8fa` the first 2882-byte probe had an unsuccessful radio event.
An independent 1930-byte control got radio confirmation without the
expected remote ACK within 150 ms. Both payloads were ultimately intact.
For subsequent comparisons a complete ordinary return transfer with
zero failed firmware events preceded each probe on the same direct link.
One control had a missing radio acknowledgement and ended the trial
before submission.

| Consecutive TCP segments | Confirmed frame lengths, bytes | Payload in the largest probe, bytes |
| ---: | --- | ---: |
| 3 | 2256, 2582, 2882, 3362, 3996, 4572 | 4236 |
| 4 | 6088 | 5648 |
| 5 | 7604 | 7060 |

Each of these eight isolated probes passed both checks. All eight
transfers verified end to end, with no completion timeouts or queue
loss. Station traffic resumed in both directions. The 3996-byte probe
was accompanied by 11 unsuccessful firmware events on other traffic.
The largest probe covered 0.67 percent of a 1 MiB return transfer.
These results establish individual frame interoperability only.

At `9d468bf`, the radio provided four distinct 8 KiB buffers. Short
tests with three, four and five segments each confirmed all 16 frames.
The first four-segment control had a radio failure, so that attempt
ended before sending any aggregate. The table covers longer runs,
each preceded by an ordinary transfer of the same size in the same
session. All connections requested a maximum segment size of 1424.

| Segments | MiB | Ordinary Mb/s (MB/s) | Windowed Mb/s (MB/s) | Confirmed / sent | Payload covered | Selected radio failures |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 3 | 1 | 5.082 (0.635) | 3.593 (0.449) | 18 / 22 | 7.272% | 4 |
| 4 | 1 | 4.883 (0.610) | 7.739 (0.967) | 164 / 168 | 88.336% | 1 |
| 5 | 1 | 4.658 (0.582) | 9.101 (1.138) | 148 / 148 | 99.596% | 0 |
| 5 | 4 | 5.172 (0.647) | 17.701 (2.213) | 592 / 592 | 99.648% | 0 |
| 5 | 8 | 5.836 (0.730) | 5.589 (0.699) | 37 / 40 | 3.104% | 3 |

In every failed series the selected radio errors were missing ACKs.
All occurred with more than 14 ms left on the channel according to
the host. One such error stopped aggregation for the rest of that
connection, even when other frames were acknowledged. The complete
TCP payloads verified via fallback. No payloads were counted twice.
The best measured result had a maximum confirmation wait of 145 ms.
It was not sustained on the 8 MiB test. Aggregation remains opt-in.

At `cb47110`, each segment count again passed the 16-frame checks.
For 1 MiB, the three-, four- and five-segment trials confirmed all
243, 186 and 147 frames and reached 7.960, 12.066 and 11.383 Mb/s
(0.995, 1.508 and 1.423 MB/s). The 4 MiB runs all stopped aggregation.
Three-segment and five-segment trials reached 207/209 and 180/183
before a TCP deadline, with all radio events successful. For both, the
duplicate bytes at the receiving TCP stack minus sender retransmissions
equaled the outstanding payload at fallback. Four segments had a radio
failure on the very first frame. None of these failures met the criteria
for resuming the trial. All payloads verified and all station checks
passed. No resumption was demonstrated in these nine runs.

Both machines used the connection reporter at `d3e2c24`. The first
TCP handshake took 40 to 11074 ms across these nine activations
(median 1016 ms). The following 18 handshakes took 8 to 588 ms
(median 121 ms). All were initiated by the computer. Only the first
connection in each activation sent the test payload to the tablet.

At `5f51558` three separate activations used two consecutive 1 MiB
transfers to the tablet. The initial and subsequent handshakes took
70 and 7 ms, 466 and 28 ms, and 82 and 95 ms. Each activation had two
inbound SYNs, two SYN-ACK submissions and two corresponding radio
successes. The first SYN to radio confirmation on the tablet took
6, 5 and 6 ms. These observations do not locate the longer delays in
the earlier sample. All six transfers and all station checks passed.

## Return traffic with fresh acknowledgements

The following runs used one computer and one tablet. Each connection
was opened by the computer over AWDL. The tablet sent a deterministic
payload checked at the receiving endpoint. Rates use the sender's data
interval, excluding the TCP handshake. The system transfer results
above remain the only verified AirDrop file measurements.

At `b8d7b33` a selected port and eight buffers yielded 19.628 Mb/s
(2.454 MB/s) over 16 MiB. A 4 MiB test returned eight groups to the
ordinary queue after missing radio acknowledgements. Fresh ordinary
acknowledgements allowed one resumption. The sender reported 5200 bytes
retransmitted and the receiver reported 5200 duplicate bytes.

At `f287ba1` ten isolated six- and seven-segment frames obtained both
radio and TCP confirmation. Five ordinary controls incurred losses
before selection and did not proceed. At `1226bb1`, only four of ten
posted series qualified. An 8 MiB transfer twice reverted to ordinary
traffic after confirming less than one percent of the payload in groups.
One six-segment run obtained all six radio confirmations but only two
TCP confirmations before the deadline. Larger frames alone did not
provide reliable sustained delivery.

At `e824fc0` all six first returns saw at least 381 pure TCP ACKs on
two-stream VHT20 and no full-size incoming packets. With three 64 MiB
downloads at each setting, median speeds were 52.681 Mb/s (6.585 MB/s)
for a 48 ms reorder hold and 60.471 Mb/s (7.559 MB/s) for 16 ms. Neither
hold expired. These samples do not establish an effect of the timer.
Only one run per setting exceeded 65 Mb/s (8.125 MB/s). The console
observer missed 35 seconds between captures on this boot.

At `7381911` the caller chose the computer without specifying a port.
Each activation included a 1 MiB warm download, then an ordinary return
and a selected return of the same size. At `f03ef4c` the computer was
selected before the initial TCP connection and no download occurred.
Each group held five segments. Rates are Mb/s (MB/s).

| MiB | Ordinary after warmup | Selected after warmup | Selected first | Groups confirmed on first return |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 4.887 (0.611) | 8.426 (1.053) | 7.702 (0.963) | 123/123 |
| 4 | 5.988 (0.749) | 15.102 (1.888) | 15.538 (1.942) | 564/564 |
| 8 | 6.374 (0.797) | 10.900 (1.363) | 18.154 (2.269) | 1140/1140 |
| 16 | 6.463 (0.808) | 18.463 (2.308) | 16.996 (2.125) | 2289/2289 |

Every listed payload verified. All aggregate frames in this table
received both acknowledgements. Ordinary packets during the selected
transfers still had 1, 0, 14 and 0 radio failures after warmup and
0, 0, 4 and 1 on first returns. Before the warm series, two controls
failed the radio check and a host script stopped once before selection.
All three were retained. The ordinary first-return control had 14 radio
failures and the repeat had zero. Across eight fresh activations, initial
handshakes ranged from 88 to 7060 ms. The tablet took 5 to 6 ms from the
initial SYN to the first successful wireless response in seven runs.
One took 414 ms after the first reply failed.

During the 16 MiB warm return, aggregate commands were outstanding
for 3.691 s within a 6.724 s interval. Of the 3.033 s between submissions
without a command in flight, 2.171 s were spent waiting according to
the peer's advertised schedule. The sender measured 7.270 s for the
full payload. Overlapping intervals count once. These are host timings.

## First returns without naming the receiver

At `b199d77` the driver selected an existing TCP flow after ordinary
traffic proved that the mapped peer was responding. No endpoint or
port was supplied to the driver. Each row used fresh discovery. The Mac
opened the connection and verified the bytes sent by the tablet. There
was no preceding download. Rates are sender Mb/s (MB/s).

| MiB | Requested MSS 1424 | Confirmed groups | System MSS | Confirmed groups |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 7.672 (0.959) | 125/125 | 3.809 (0.476) | 109/109 |
| 4 | 15.902 (1.988) | 558/558 | 10.423 (1.303) | 544/544 |
| 8 | 17.198 (2.150) | 1145/1145 | 16.225 (2.028) | 1143/1143 |
| 16 | 18.874 (2.359) | 2301/2301 | 17.234 (2.154) | 2296/2296 |

These five-segment groups all received both acknowledgements. Ordinary
transmissions in the same connections had 0, 1, 3 and 1 radio failures
with the requested MSS, and 15, 12, 0 and 0 with the default. In the
default 8 and 16 MiB samples the Mac waited about 428 and 429 ms after
connection readiness for the first data. This accounts for most of the
difference between the two measured intervals. Use the sender interval
for the comparison. The first short requested-MSS test reached only
three outstanding groups. A repeat reached all four.

At `3921421`, five-segment transmission passed on 1 MiB with 122/122
groups. Six segments in 9120-byte frames passed a 16-group run. Two
longer attempts confirmed only the first of five groups, even though
each had five successful radio completions. A seven-segment short
trial similarly confirmed five of nine. A six-segment trial with
8136-byte frames confirmed one of five. With 8232-byte frames, 1, 4 and
8 MiB passed with 117, 522 and 1066 groups, respectively. The 16 MiB
run then confirmed only one of five, returning 5.817 Mb/s (0.727 MB/s)
overall. Three ordinary controls using MSS 1188 had radio failures,
so no groups were attempted with that value.

Every started payload in these comparisons arrived intact, including
those finished by ordinary transmission after a deadline. Each activation
was followed by station reachability checks. No nonzero transmit
timestamps were reported by the management completion path. These
results establish neither a sustainable group size nor an AirDrop rate.
