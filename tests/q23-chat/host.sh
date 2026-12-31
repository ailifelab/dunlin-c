#!/bin/bash
source tests/q23-chat/env.sh
tag=${1:?}; shift
log="$R/$tag-host.log"
[[ ! -e "$log" ]]
exec >"$log" 2>&1
date -u
pin
shasum -a 256 "$D"/{Host.swift,host.py,peer.py,media.py,denial.py} "$W/host"
echo "$@"
python3 -Bu "$D/host.py" "$CLI" "$LIB" "$W/host" "$@"
pin
