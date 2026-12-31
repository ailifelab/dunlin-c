source tests/q23-live/env.sh
ulimit -c 0
identity_hash
"$py" -Bu "$s/run.py" "$sdk" "$cli" "$d/window" "$@"
identity_hash
