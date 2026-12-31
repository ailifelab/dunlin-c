source tests/q23-models/env.sh
python3.12 -IBu "$t/host.py" "$base" "$lib"
python3.12 -IBu "$t/cross.py" "$cli" "$lib" "$base"
