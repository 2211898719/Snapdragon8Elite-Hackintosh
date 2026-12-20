# OSS privacy / secret / binary audit (TASK-OSS-001)

Read-only scan of all files in `/Volumes/project/piano-macos/`
(excluding `.git/`, `src/`, `reference/`, `out/`, `local/`,
`.archive-post-fix14-20261219/`). At scan time only 30 files are
tracked by git, so "tracked or non-ignored" covers nearly the whole
working tree. No builds, no Debian/tablet actions were taken.

## Findings

| Category | Pattern | Hits | Where |
|---|---|---|---|
| Device identity | `<YOUR_SERIAL>`, `<YOUR_MLB>`, `02:00:00:00:00:01` | 36 files | 28 in `docs/handoff/**`; 8 outside: `docs/apple-ecosystem/wifi-p2p-awdl/{wifi_p2p_awdl_host.cpp, WIFI-P2P-AWDL-DESIGN.md, fix_en0_plist.pl, test_fix_en0_plist.sh}`, `docs/apple-ecosystem/INTEGRATION-PATCHES.md`, `docs/apple-ecosystem/homekit-vfs-necp/HOMEAPP-VFS-NECP-DESIGN.md`, `docs/apple-ecosystem/non-sep-daemons/NON-SEP-DAEMON-AUDIT.md`, `tools/check-piano-adt-invariants.py` |
| Private LAN IPs | `piano-debian`, `<TABLET_IP>` | 225 files | Mostly `docs/handoff/**` (213); outside: `docs/native-metal-v2/**` build scripts & plans, `docs/usb-host-hdmi/*.md` (4) |
| Passwords / tokens | `password=`, GitHub token prefix, AWS access-key prefix, ssh passwords | 0 real | Only false positives (precision qualifier `highp` in Mesa docs under `docs/native-metal-v2/v0016-*`) |
| Proprietary binaries | `*.img`, `*.mbn`, `*.bin`, `*.macho`, `*.p12`, `*.dylib` | 0 | None outside excluded dirs; Mach-O magic scan of `docs/`, `refs/`, `tools/` source files: none |
| `docs/handoff/` leak risk | working notes with IPs, identities, prompts, raw AGX JSON | 213+ files | Contains the bulk of both identity and IP hits |

## Classification

### MUST-CLEAN before any private push

1. **Device identity strings (36 files).** Real serial / MLB /
   MAC. Remediation: scrub the values (replace with `REDACTED`
   or masked placeholders) in the 8 non-handoff files; move
   `docs/handoff/` to a separate private branch / archive and
   keep it out of the public repo.
2. **Private LAN IPs (225 files).** `piano-debian` / `<TABLET_IP>`
   identify the home network. Remediation: in public docs use
   `piano-debian` / `Debian Linux`; scrub `docs/native-metal-v2/**`
   build scripts and `docs/usb-host-hdmi/*.md` (replace with
   `piano-debian`); `docs/handoff/` goes to the private branch
   with item 1.
3. **`docs/handoff/` wholesale.** Working prompts, raw agent
   outputs and verdict JSONs are internal process data, not
   open-source documentation. Remediation: keep on a private
   branch (e.g. `private/handoff-archive`); do not merge into
   the public history.

### SAFE-TO-KEEP

- No proprietary binaries, signing keys, or tokens found outside
  the excluded build/reference trees (`.gitignore` already covers
  `*.img`, `*.mbn`, `*.bin`, `*.p12`, `*.dylib`, `*.key`, `*.pem`,
  `src/`, `reference/`, `out/`, `local/`).
- `config/machine.env`, `local/identity.json`, `telemetry/`,
  `native-metal-v2/`, `.archive-post-fix14-20261219/`,
  `fb_fetch_mask` and `local/internal-testkit/` verified ignored
  via `git check-ignore` (all IGNORED).
- `docs/zh-CN/`, `docs/reproducible-build/` (except the two
  scrub items above), `README*`, `CONTRIBUTING*`, `LICENSE`,
  `NOTICE`, `.github/**` contain no secrets.

## Recommended order

1. Scrub identity/IP values in the 12 non-handoff files.
2. Move `docs/handoff/` to a private branch; add
   `docs/handoff/` to `.gitignore` for the public repo (keep the
   archive in the private branch).
3. Re-run this audit; only then push the private repo.
4. Public push only after `TASK-REPRO-001` acceptance.

## Post-scrub verification (2026-12-20)

After scrubbing 27 files and adding `docs/handoff/`, `.claude/`,
`.opencode/`, `opencode.jsonc` to `.gitignore`, a comprehensive
scan over `git ls-files --cached --others --exclude-standard`
(excluding the 3 tracked `docs/handoff/` files that the orphan
commit removes) gives:

| Check | Result |
|---|---|
| Files scanned | 923 (excl. 3 tracked `docs/handoff/`) |
| Total size ready to commit | 19.2 MiB |
| Serial / MLB / Wi-Fi MAC hits | 0 |
| Private LAN IP hits | 0 |
| Password / token hits | 0 |
| Forbidden extensions (`.img`, `.mbn`, `.p12`, `.key`, `.pem`, `.dylib`, `.macho`) | 0 |
| Files > 5 MiB | 0 |
| `python3 -m unittest discover -s tools/tests` | 11/11 OK |
| `python3 tools/repro-check.py --skip-debian` | exit 0 |
| `python3 -m py_compile tools/check-piano-adt-invariants.py` | OK |

`reviews/TASK-BO-LIFETIME-001.md` contains no secrets (verified
before scrubbing) and was left untouched. Non-blocking note:
`reviews/test-evidence/TASK-TEST-000/**/*.o` host-built object
files (≤ 192 KiB each) are not in the forbidden list but are
build artifacts; consider excluding `reviews/test-evidence/`
from the public repo.
