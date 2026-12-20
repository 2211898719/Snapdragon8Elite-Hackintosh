## Summary

What changed and why:

## Checklist

- [ ] `doctor.sh → build.sh → verify.sh` all pass (output summary attached)
- [ ] `docs/reproducible-build/inventory.json` updated if build inputs changed
- [ ] `tools/repro-check.py` passes (local and Debian Linux, exit code 0)
- [ ] RAM-boot evidence attached for device-behaviour changes (console log, SHA-256, RAM class, ROM)
- [ ] No Apple / Qualcomm binaries (`*.img`, `*.mbn`, `*.bin`, `*.macho`, `*.p12`, `*.dylib`, ...)
- [ ] No personal identity data (serial numbers, MACs, platform UUIDs, passwords, tokens)
- [ ] New code under MIT; third-party code keeps its license and is registered in `NOTICE`
