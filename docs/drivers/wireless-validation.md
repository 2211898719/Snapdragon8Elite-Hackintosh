# AirDrop and AWDL on Xiaomi Pad 8 Pro

This change targets the QCC2072 radio. Rebuild **both** PianoWifi and
PianoWifiEthernet. The receive callback now borrows a batch of ordered
Ethernet frames for the duration of one call. Mixing old and new kexts
would leave mismatched callback versions.

Keep the existing Bluetooth and AirDrop userland components. With
`piano-wifi-awdl=1`, the optional `piano-wifi-awdl-stream=1` enables direct
receive aggregation for a verified local TCP stream. It defaults to off.
The ordinary path also has changes to scheduling, retry handling, queueing
and delivery. The boot profile in this pull request is unchanged.

* Receive agreements are scoped to a direct peer and traffic identifier.
  Station Block Ack completions and reorder storage remain separate.
  During teardown, the firmware must finish using a queue before reuse.
* Data transmission checks the active channel interval. Queued acknowledgement
  handling preserves duplicate acknowledgements and selective feedback.
* The optional idle receive filter is documented in
  [AirDrop progress and radio controls](airdrop-progress.md). A value of
  176 requests VHT20, radio filter selection without a second monitor
  interface and renewal of busy station receive queues on close. The
  default is zero. Changing it during a transfer returns a busy error.
* To disable automatic aggregation, remove `piano-wifi-awdl-stream=1`
  from the next RAM boot. Use the previous matched pair of kexts to
  revert the changes to the ordinary path as well.

## Measurements

Hardware was one 16 GB / 512 GB tablet running macOS 27.3 (26C5035r) at
120 Hz, a Mac and a shared access point. Tests used temporary RAM boots
with other local hardware fixes. Only the Wi-Fi sources and optional
wireless test tools are included here. See the
[RAM boot and transfer evidence](airdrop-evidence.md).
Rates are decimal. Background traffic was uncontrolled.

| Test | Mac to tablet, Mb/s (MB/s) | Tablet to Mac, Mb/s (MB/s) |
| --- | ---: | ---: |
| System AirDrop, earlier driver, 32 MiB / 8 MiB | 34.322 (4.290) | 5.977 (0.747) |
| Direct TCP, upstream v0.7.5, 16 MiB / 8 MiB | 6.841 (0.855) | 0.290 (0.036) |
| Direct TCP, proposed driver, filter 176, 64 MiB / 16 MiB | 67.747 (8.468) | 6.533 (0.817) |

The upstream 8 MiB return test timed out at the normal limit and completed
with a 300 s limit. The payload sizes and time limits differ. These are
individual observations. The direct TCP runs use Network.framework on
awdl0 and verify all payload bytes. They exclude the sharing service,
recipient selection and file I/O. The proposed driver still needs a new
system transfer in both directions. No 65 Mb/s system result is claimed.

## Reproduction

1. On the Linux build host run `bash tooling/k27/build-native-piano-wifi.sh`
   and `bash tooling/k27/build-native-piano-wifi-ethernet.sh`. Build the
   optional userspace checks with `bash tooling/linux/build-device-checks.sh`.
2. Follow the normal RAM image checks. Run a baseline at the default
   settings first. To repeat the opt-in test, enable the stream argument
   at boot and set `machdep.piano_wifi_awdl_rx_filter` to 176 only while
   idle. Read it back. If busy, stop the trial without changing it.
3. For a system test, use two uniquely named temporary test files. Select
   the intended receiver in the system AirDrop picker. Check the final
   file size and entire SHA-256 against the source. Match the sender's
   single UPLOAD interval. Report recipient selection time separately.
4. For the independent direct test, use `piano-awdl-check` on each endpoint
   as documented [here](airdrop-progress.md). Compare the receiver's
   verified byte count with the sender's acknowledged count. Test ordinary
   Wi-Fi in both directions concurrently and after the direct link closes.
   Restore the idle filter to zero. Reassociation counts as a failed run.
5. Repeat after wake. Record any queue drops, stalled connections and
   missing measurements. Keep network addresses and console logs local.
