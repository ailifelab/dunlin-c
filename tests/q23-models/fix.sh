source tests/q23-models/env.sh
python3.12 -Bu tests/desktop_model_switch_meter.py "$lib"
python3.12 -IBu "$t/price.py" "$cli" "$lib" "$base"
python3.12 -IBu "$t/switch.py" "$base/fixture-cli" "$lib" "$base"
p=dunlin-copilot/macos/Sources/DunlinApp/Providers
swiftc "$p/PublicModelPricing.swift" "$p/ReferencePriceNumber.swift" tests/public_model_pricing.swift -o "$base/parser"
shasum -a 256 "$base/parser"
"$base/parser"
python3.12 -Bu tests/cli_desktop_controls.py "$base/fixture-cli" "$lib" chat_settings
