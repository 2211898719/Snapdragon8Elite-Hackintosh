# SPDX-License-Identifier: BSD-2-Clause-Patent
UNAME_S := $(shell uname -s)
OUT ?= ../../../out/piano-usbc
SIGN4K ?= $(firstword $(wildcard ../../../tooling/k27/sign_macho_4k.py) $(HOME)/piano-macos-build/bin/sign_macho_4k.py)
PYTHON ?= python3

ifeq ($(UNAME_S),Darwin)
CC := xcrun --sdk macosx clang
TARGET_FLAGS := -arch arm64e
HOST_CC := xcrun clang
else
CLANG_BIN := $(firstword $(wildcard /opt/unixnu-linux/llvm/bin/clang) $(shell command -v clang 2>/dev/null))
SDK ?= $(firstword $(wildcard /opt/unixnu-linux/sdks/MacOSX26.1.sdk))
LLD_DIR ?= $(firstword $(wildcard $(HOME)/piano-macos-build/bin))
CC := $(CLANG_BIN)
TARGET_FLAGS := -target arm64e-apple-macos27.0 -isysroot "$(SDK)" -B"$(LLD_DIR)" -fuse-ld=lld -Wl,-headerpad_max_install_names
HOST_CC ?= $(firstword $(wildcard /usr/bin/clang) $(shell command -v clang 2>/dev/null) cc)
endif

CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
IDENTIFIER := org.unixnu.piano.usbc-ctl
UNSIGNED := $(OUT)/piano-usbc-ctl.unsigned
BINARY := $(OUT)/piano-usbc-ctl
SIGNED_STAMP := $(OUT)/.signed

.PHONY: all sign verify test clean
all: $(SIGNED_STAMP)

$(UNSIGNED): piano-usbc-ctl.c Makefile
ifneq ($(UNAME_S),Darwin)
	@test -x "$(CC)" || { echo "Missing cross clang: $(CC)" >&2; exit 1; }
	@test -d "$(SDK)" || { echo "Missing macOS SDK: $(SDK)" >&2; exit 1; }
endif
	mkdir -p "$(OUT)"
	$(CC) $(TARGET_FLAGS) $(CFLAGS) piano-usbc-ctl.c -o "$@"

$(SIGNED_STAMP): $(UNSIGNED)
ifeq ($(UNAME_S),Darwin)
	cp "$(UNSIGNED)" "$(BINARY)"
	/usr/bin/codesign --force --sign - --identifier "$(IDENTIFIER)" "$(BINARY)"
	/usr/bin/codesign --verify --strict --verbose=2 "$(BINARY)"
else
	@test -f "$(SIGN4K)" || { echo "Missing sign_macho_4k.py: $(SIGN4K)" >&2; exit 1; }
	$(PYTHON) "$(SIGN4K)" --identifier "$(IDENTIFIER)" --output "$(BINARY)" "$(UNSIGNED)"
	$(PYTHON) "$(SIGN4K)" --verify "$(BINARY)"
endif
	chmod 0755 "$(BINARY)"
	touch "$@"

sign: $(SIGNED_STAMP)

verify: $(SIGNED_STAMP)
ifneq ($(UNAME_S),Darwin)
	$(PYTHON) "$(SIGN4K)" --verify "$(BINARY)"
	$(PYTHON) -c 'import struct,sys;b=open(sys.argv[1],"rb").read();i=b.index(b"\xfa\xde\x0c\x02");ps=struct.unpack(">IIIIIIIII BBBBI",b[i:i+44])[12];assert ps==12,f"bad pageShift={ps}";print(f"verified pageShift={ps} ({1<<ps} B)")' "$(BINARY)"
	sha256sum "$(BINARY)"
	$(PYTHON) "$(SIGN4K)" --verify --cdhash "$(BINARY)"
endif

test:
	CC="$(HOST_CC)" bash tests/test_piano_usbc_ctl_host.sh

clean:
	rm -rf "$(OUT)"
