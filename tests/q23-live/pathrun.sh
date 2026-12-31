source tests/q23-live/env.sh
ulimit -c 0
identity_hash
"$py" -Bu "$s/paths.py" "$cli" "$sdk" "$d/paths"
identity_hash
