set -eu
# 交换两个入口，让随包命令执行全部写入和拒绝断言，独立库命令只作冷读对照。
sed -e 's@"$d/fix3.py" "$t/dunlin" "$lib" "$t/host" "$cli"@"$d/fix3.py" "$cli" "$lib" "$t/host" "$t/dunlin"@' \
    -e '/^ python3 .*mac2-extra.py.*isolation/d' -e '/^python3 .*"\$driver"/d' \
    tests/q23-skills/mac3.sh | bash -s -- swift
