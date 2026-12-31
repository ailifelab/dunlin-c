source tests/q23-models/env.sh
for test in cli_desktop_providers cli_desktop_models cli_q21_gap; do
  echo "python3.12 -Bu tests/$test.py cli sdk"
  python3.12 -Bu "tests/$test.py" "$cli" "$lib"
done
python3.12 -Bu tests/cli_desktop_controls.py "$cli" "$lib" chat_settings
