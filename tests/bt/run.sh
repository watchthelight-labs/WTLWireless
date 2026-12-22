#!/bin/bash
# <wtl> project: wtlwireless | file: tests/bt/run.sh | author: watchthelight </wtl>
# Host tests for the Bluetooth part: the USB ids in its Info.plist. Writes nothing.
set -euo pipefail
cd "$(dirname "$0")"
python3 -I plist_ids_test.py
