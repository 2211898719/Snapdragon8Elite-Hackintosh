#!/usr/bin/env python3
"""Verify the GICv3 inter-processor interrupt sequence in ArmCpu::signalCPU."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

SYMBOL = "__ZN6ArmCpu9signalCPUEP5IOCPU"


def check(disassembly):
    """Require a contiguous, ordered sequence in this function only."""
    inside = False
    insns = {}
    for line in disassembly.splitlines():
        label = re.fullmatch(r"\s*[0-9a-fA-F]+ <([^>]+)>:", line)
        if label:
            if inside:
                break
            inside = label[1] == SYMBOL
            continue
        match = re.fullmatch(r"\s*([0-9a-fA-F]+):\s*(\S.*?)\s*", line)
        if inside and match:
            insns[int(match[1], 16)] = " ".join(match[2].lower().split())
    if not insns:
        raise ValueError("missing ArmCpu::signalCPU (use an unstripped input)")
    for pc, instruction in insns.items():
        if (re.fullmatch(r"msr icc_sgi1r_el1,\s*x(?:[0-9]|[12][0-9]|30)", instruction)
                and insns.get(pc - 4) == "dsb ishst"
                and insns.get(pc + 4) in ("isb", "isb sy")):
            return pc
    raise ValueError("ArmCpu::signalCPU lacks dsb ishst / msr ICC_SGI1R_EL1 / isb")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, nargs="+", help="ArmCpu.o, archive or unstripped kernel")
    parser.add_argument("--objdump", default=os.getenv("LLVM_OBJDUMP"))
    args = parser.parse_args()
    tool = args.objdump or shutil.which("llvm-objdump")
    if not tool and os.getenv("UNIXNU_TOOLCHAIN"):
        tool = Path(os.environ["UNIXNU_TOOLCHAIN"]) / "llvm/bin/llvm-objdump"
    if not tool:
        parser.error("set LLVM_OBJDUMP or add llvm-objdump to PATH")
    for path in args.input:
        try:
            result = subprocess.run([tool, "-d", "--no-show-raw-insn",
                                     "--disassemble-symbols=" + SYMBOL, path.resolve()],
                                    check=True, text=True, stdout=subprocess.PIPE)
            address = check(result.stdout)
        except (OSError, ValueError, subprocess.CalledProcessError) as error:
            print(f"FAIL {path}: {error}", file=sys.stderr)
            return 1
        print(f"PASS {path}: ArmCpu::signalCPU sends SGI at {address:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
