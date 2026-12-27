# Wireless device evidence, 2026-12-27

Xiaomi Pad 8 Pro, 16 GB RAM, 512 GB UFS, QCC2072, macOS 27.3 (26C5035r),
120 Hz, temporary RAM boot. The test images include other device work.
No image or unit-specific identity is distributed.

## Proposed Wi-Fi sources

* RAM image SHA-256 `6d0feee18bafe0c8458d63a6eb0e140cf3a432132953772c60ef9a946faa0d3f`
* PianoWifi.o SHA-256 `2ac0029cdd034e1b222ff8513dbdaf7d0385a480c722ea59ce951d427567ab56`
* PianoWifiEthernet.o SHA-256 `62b0fd4ab51a68c36fd3a1b20a7542746df3e352e8f2108bfd4d95e2770d5141`

Selected validation output with no addresses or filenames follows.

```text
awdl_host: ALL PASS (226801 checks across 12 suites, 0 failures)
PASS  Gate 6B golden-baseline diff: golden baseline clean: 0 allowlisted per-machine change(s), no other ADT drift, no fat32 file-list drift
ALL GATES PASS
TX event=acknowledged code=0 elapsed=8.049 bytes=67108864 total=67108864 data_s=7.9247 Mbps=67.747 close_ms=4.802
RX event=verified code=0 elapsed=9.002 bytes=67108864 total=67108864 data_s=7.9086 Mbps=67.884 close_ms=14.420
RX event=verified code=0 elapsed=20.650 bytes=16777216 total=16777216 data_s=20.5357 Mbps=6.536 close_ms=3.874
TX event=acknowledged code=0 elapsed=21.618 bytes=16777216 total=16777216 data_s=20.5446 Mbps=6.533 close_ms=4.538
```

With filter 176, five concurrent downloads paired 64 MiB over awdl0
with 4, 4, 12, 64 and 4 MiB over en0. The last followed a timed
resume. All completed and passed immediate and delayed gateway and
peer reachability checks. Each submitted a station queue renewal with
window 256. The one-frame pre-agreement window has only host coverage.
Earlier trials could leave en0 associated without unicast connectivity.
Keep the default filter unchanged pending wider testing.

## System AirDrop on the earlier receive path

The system test preceded the queue isolation and coexistence revisions.
The two SHA-256 values below identify synthetic test payloads. On both
machines the completed file size and digest agreed. The return transfer
required choosing the Mac. A subsequent attempt at the recipient picker
never reached UPLOAD and has no throughput result.

```text
direction=mac_to_tablet transport=AirDropNW bytes=33554432 exact_sha256_match=True sha256=9e5779aaf0b4389a84255fb444e7450653bf4593ee51a2574a227fc40cd497e3
upload_s=7.821 Mbps=34.322 MBps=4.290
direction=tablet_to_mac transport=AirDropNW bytes=8388608 exact_sha256_match=True sha256=8c52b8c8f3717560549a7048074f4fd880ca1ecbfb0a4a6b86db65beed61d021
upload_s=11.227 Mbps=5.977 MBps=0.747
```

For test scope and controls see [wireless validation](../drivers/wireless-validation.md).
