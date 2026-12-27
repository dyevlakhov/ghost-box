#!/bin/sh
# Scenarios under Wine, each in its own prefix and display, 4 at a time. Usage: test/run.sh [scenario...]
# GHOST_SHOT=path/to/ghost-shot.asi adds the run with both plugins.
cd "$(dirname "$0")/.."
[ "$ONE" ] || sh build.sh || exit 1 # never test an old build
CXX=i686-w64-mingw32-g++-posix
[ "$ONE" ] || { g++ -std=c++17 -Wall -Wextra test/core_test.cpp -o build/core_test && build/core_test || exit 1
  $CXX -O1 -static -shared -w test/example.cpp -o build/example.asi || exit 1
$CXX -O1 -static -w test/game.cpp -o build/game.exe -ld3d9 -lgdi32 -lwinmm || exit 1; }
W="env -i HOME=/tmp/gbx-home PATH=/usr/bin:/bin WINEDEBUG=-all WINEDLLOVERRIDES=mscoree,mshtml="
mkdir -p /tmp/gbx-home
[ -d /tmp/gbx-template ] || $W WINEPREFIX=/tmp/gbx-template xvfb-run -a sh -c 'wineboot -i; wineserver -w' >/dev/null 2>&1
one() {
  s=$1; d=/tmp/gbx/$s; rm -rf "$d"; mkdir -p "$d"
  cp -a /tmp/gbx-template "$d/prefix"
  cp build/*.asi build/game.exe "$d"; [ -n "$GHOST_SHOT" ] && cp "$GHOST_SHOT" "$d/ghost-shot.asi"
  p=ghost-box.asi; [ "$s" = both ] && p=ghost-box.asi,ghost-shot.asi; [ "$s" = both2 ] && p=ghost-shot.asi,ghost-box.asi
  cd "$d"; t=25; [ "$s" = hangkill ] && t=20; [ "$s" = measure ] && t=95
  timeout 130 $W WINEPREFIX="$d/prefix" xvfb-run -a -s "-screen 0 1280x720x24" sh -c "timeout $t wine game.exe $p $s; echo exit \$?; timeout 25 wine game.exe ghost-box.asi next; wineserver -k" >out.txt 2>&1
  find prefix \( -path '*ghost-box*' -name '*.txt' -o -path '*ghost-box*' -name '*.csv' -o -path '*screens*' -name '*.png' \) -exec cp {} . \;
}
check() { # scenario, report kinds expected after both launches (session is always there), text in the report
  got=$(cd "/tmp/gbx/$1" && ls | sed -n 's/^..-..-..-\(.*\)\.txt$/\1/p' | grep -v session | sort -u | tr '\n' ' ')
  if [ "$got" = "$2" ] && { [ -z "$3" ] || cat "/tmp/gbx/$1"/??-??-??-* "/tmp/gbx/$1"/*.csv 2>/dev/null | grep -q "$3"; } &&
     [ "$(grep -c '^frames .*resets 1/1, bad 0' "/tmp/gbx/$1/out.txt")" -ge 1 ]; then echo "ok   $1"; else echo "FAIL $1: got '$got'"; fi
}
expect() {
  case $1 in
    hang) check $1 "hang " "зависла на 7,.*example.asi";;
    probehang) check $1 "hang " "зависла на 7,";;
    hangkill) check $1 "hang " "так и не отвисла";;
    crash) check $1 "crash " "вылетела, вероятно, в example.asi";;
    overflow) check $1 "crash " "переполнение стека";;
    seh) check $1 "crash " "при следующем запуске";;
    kill|handledkill) check $1 "exit " "без сообщения об ошибке";;
    measure) check $1 "" "^[0-9][0-9]\.[0-9][0-9]\..*;4,[0-9]*;2,";;
    objects) check $1 "" "карта;777 (X 5 Y 6 Z 7);2;[0-9,]*;2;4;"; grep -q "not put back" /tmp/gbx/$1/out.txt && echo "FAIL $1: not put back";;
    both|both2) check $1 ""; ls /tmp/gbx/$1/*.png >/dev/null || echo "FAIL $1: no screenshot";;
    *) check $1 "";;
  esac
}
export GHOST_SHOT W
if [ "$ONE" ]; then one "$ONE"; exit; fi
list=${*:-plain hang hangkill probehang crash overflow seh kill handled handledkill exitproc slashq altf4 close unhook nopresent objects measure ${GHOST_SHOT:+both both2}}
echo $list | tr ' ' '\n' | xargs -P 5 -I{} env ONE={} sh test/run.sh
for s in $list; do expect $s; done
