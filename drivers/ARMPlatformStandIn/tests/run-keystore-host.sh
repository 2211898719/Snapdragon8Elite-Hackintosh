#!/bin/bash
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
CXX=${CXX:-clang++}
"$CXX" -std=c++20 -O2 -g -Wall -Wextra -Werror -I "$T/stubs" "$T/keystore_test.cpp" -lcrypto -o "$T/keystore_test"
"$T/keystore_test"
"$CXX" -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
  -I "$T/stubs" "$T/keystore_test.cpp" -lcrypto -o "$T/keystore_test_asan"
ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} "$T/keystore_test_asan"
