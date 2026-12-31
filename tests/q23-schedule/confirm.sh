set -eu
t=$1
p=tests/q23-schedule
python3 -B "$p/confirm.py" > "$t/Driver.swift"
swiftc -swift-version 5 -parse-as-library -target arm64-apple-macosx26.0 -module-cache-path "$t/cache" -I include -import-objc-header include/dunlin/knowledge.h "$t/Driver.swift" "$3" -o "$t/swift-owner"
shasum -a 256 "$t/Driver.swift" "$t/swift-owner"
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" NO_PROXY=127.0.0.1 python3 -Bu "$p/confirm_cases.py" "$2" "$3" "$t/swift-owner"
