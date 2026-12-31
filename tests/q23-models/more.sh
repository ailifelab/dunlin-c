source tests/q23-models/env.sh
python3.12 -Bu tests/cli_desktop_controls.py "$cli" "$lib" settings standalone
python3.12 -Bu tests/cli_desktop_batch.py "$cli" "$lib"
python3.12 -Bu tests/cli_desktop_discovery.py "$cli" "$lib"
