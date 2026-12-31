#!/bin/bash
# 保留纯调度候选的全部头文件相等检查。这里只接受额外明确指定的暂停枚举候选，
# 其余头、导出符号和旧持久状态编号均须与固定库完全相同。
set -euo pipefail
test ! -s proof/added
test ! -s proof/removed
sha256sum -c - <<'PINS'
d5922630ff179b48b50ae393b50dee85ccab5597a1321222c16f65c06dd0db51  fixed/include/dunlin/schedule_store.h
0e0ba873e8e88f05f6947028170dc037a328f6125ceea67af77a73b817a88f81  sdk/include/dunlin/schedule_store.h
5cd8c6d9058e463610bec11b9b5cca70ec3b1683982e02ec35e60233df89ff10  dev/modules/schedule_store/store.c
PINS
diff -u fixed/include/dunlin/schedule_store.h sdk/include/dunlin/schedule_store.h > proof/paused.diff || test "$?" -eq 1
test -s proof/paused.diff
mkdir expected
cp -R fixed/include/dunlin expected/
cp dev/include/dunlin/schedule_store.h expected/dunlin/
diff -qr expected/dunlin sdk/include/dunlin
for lang in c cpp; do
    case $lang in
        c) compiler=(gcc -std=c11 schedule-compat.c) ;;
        cpp) compiler=(g++ -std=c++11 -x c++ schedule-compat.c -x none) ;;
    esac
    for name in fixed sdk; do
        flags=()
        if [[ $name == sdk ]]; then flags=(-DTEST_PAUSED); fi
        "${compiler[@]}" -UNDEBUG -Wall -Wextra -Werror "${flags[@]}" -I"$name/include" -I"$name/deps/include" \
            "$name"/lib/lib{dunlin-embedded-agent,sqlite3}.a -pthread -lm \
            -Wl,-Map,"proof/$name-$lang-schedule.map" -o "$name-$lang-schedule"
        sha256sum "$name-$lang-schedule" >> proof/probes.sha256
    done
    mkdir "schedule-$lang"
    (
        cd "schedule-$lang"
        before="../fixed-$lang-schedule"
        after="../sdk-$lang-schedule"
        "$before" layout > before
        "$after" layout > after
        cmp before after
        cat after
        "$before" create
        "$after" pause
        "$before" rollback
        "$after" cancel
        "$before" reopen
    ) | tee "proof/paused-$lang.log"
done
cmp proof/paused-c.log proof/paused-cpp.log
echo 'PASS exact paused header delta, C11/C++11 layout and cross-version cold state checks'
