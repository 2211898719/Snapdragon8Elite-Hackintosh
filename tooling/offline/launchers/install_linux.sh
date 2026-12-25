#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")"

SCRIPT="runtime/tools/piano-install"
if [[ ! -f "$SCRIPT" ]]; then
  SCRIPT="tools/piano-install"
fi

exec python3 "$SCRIPT" wizard --bundle "$(pwd)"
