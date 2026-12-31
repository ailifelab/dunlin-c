#!/bin/bash
set -eu
bash tests/q23-chat/compile.sh "$1"
bash tests/q23-chat/host.sh "$@"
