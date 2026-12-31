source tests/q23-live/env.sh
test "$version" = 3
identity_hash
shasum -a 256 "$s/files.sh" "$s/verify_files.py"
for binary in "$lib" "$sdk"; do
  "$py" -Bu "$s/verify_files.py" "$binary"
done
identity_hash
