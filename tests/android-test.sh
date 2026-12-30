#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Pete Walton
# Runs the APK in an Android emulator, and takes pictures along the way.
set -ex
mkdir -p shots
trap 'adb logcat -d > shots/logcat.txt || true' EXIT
P=uk.kilobyte.vitamink
shot() { adb exec-out screencap -p > shots/$1.png; }
key() { for k in "$@"; do adb shell input keyevent KEYCODE_$k; done; }
alive() { adb shell pidof $P; }
adb shell settings put secure immersive_mode_confirmations confirmed
adb install -r "$1"
adb logcat -c
adb shell am start -W -n $P/.MainActivity; sleep 4
shot 01-home
adb shell appops set $P MANAGE_EXTERNAL_STORAGE allow
adb shell am force-stop $P
adb shell mkdir -p /sdcard/VitaminK/games
adb push programs/vitamink-demo.vpk /sdcard/VitaminK/games/demo.vpk
echo "not a program" > junk.vpk; adb push junk.vpk /sdcard/VitaminK/junk.vpk
adb shell am start -W -n $P/.MainActivity; sleep 4
shot 02-home-files
# the demo, upright: touch controls below. Two fingers aren't possible here, so one thing at a time
W=1080
adb shell input tap $((W / 4)) 480; sleep 5
shot 03-demo-upright
adb shell input swipe 540 500 700 600 1500 & sleep 1; shot 04-touching; wait
adb shell input swipe 830 1500 832 1502 1500 & sleep 1; shot 05-button; wait
adb shell settings put system accelerometer_rotation 0; adb shell settings put system user_rotation 1; sleep 3
adb shell input tap 1200 500; sleep 1 # (and the first press after a touch counts)
shot 06-demo-sideways
# a gamepad: the touch controls go away
adb shell input keyevent --longpress KEYCODE_BUTTON_A; adb shell input keyevent --longpress KEYCODE_DPAD_LEFT; sleep 1
shot 07-gamepad
adb shell input keycombination -t 300 KEYCODE_BUTTON_SELECT KEYCODE_BUTTON_START; sleep 1
shot 08-menu
key DPAD_UP DPAD_UP BUTTON_A; sleep 1; shot 09-details; key BUTTON_A; sleep 1
key BUTTON_B; sleep 1; alive
key HOME; sleep 2; adb shell am start -W -n $P/.MainActivity; sleep 3; shot 10-back-again
key BACK; sleep 1; key DPAD_UP BUTTON_A; sleep 2; shot 11-closed
adb shell settings put system user_rotation 0; sleep 2
# an unfolded phone
adb shell wm size 1812x2176; adb shell wm density 420; sleep 3; shot 12-unfolded-home
adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/demo.vpk -t application/octet-stream -n $P/.MainActivity; sleep 5
adb shell input tap 900 300; sleep 1
shot 13-unfolded-demo
adb shell wm size reset; adb shell wm density reset; sleep 2
# two screens
adb shell settings put global overlay_display_devices 1240x1080/320; sleep 4; shot 14-two-screens
key BACK; sleep 3; shot 14a-menu; key DPAD_DOWN DPAD_DOWN DPAD_DOWN BUTTON_A; sleep 4; shot 15-swapped
adb shell input keycombination -t 300 KEYCODE_BUTTON_SELECT KEYCODE_DPAD_DOWN; sleep 4; shot 15a-swapped-back
adb shell settings delete global overlay_display_devices; sleep 3; shot 16-one-again; alive
# a file that isn't what it says
adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/junk.vpk -t application/octet-stream -n $P/.MainActivity; sleep 2; shot 17-junk
# the self-test, against a real Vita's
adb shell am force-stop $P
adb push programs/vitamink-selftest.vpk /sdcard/VitaminK/games/selftest.vpk
adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/selftest.vpk -t application/octet-stream -n $P/.MainActivity; sleep 9
shot 18-selftest; adb pull /sdcard/VitaminK/log.txt shots/log.txt; grep "build 0.1" shots/log.txt
adb pull /sdcard/VitaminK/ux0/data/vitamink-selftest/results.txt shots/results.txt
python3 tests/selftest/compare.py --slow < shots/results.txt
# drawing, message boxes and the keyboard
adb shell am force-stop $P; adb logcat -c
adb push programs/vitamink-graphics.vpk /sdcard/VitaminK/games/graphics.vpk
adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/graphics.vpk -t application/octet-stream -n $P/.MainActivity; sleep 25
shot 19-message; key DPAD_DOWN BUTTON_A; sleep 3
shot 20-keyboard; adb shell input text a; sleep 1; key ENTER; sleep 3
shot 21-graphics
adb logcat -d -s VitaminK | tail -20
adb pull /sdcard/VitaminK/ux0/data/vitamink-graphics/results.txt shots/graphics.txt
python3 tests/graphics/compare.py < shots/graphics.txt || echo "(not the same as on Linux)"
# a film, with the device's own decoders
adb shell am force-stop $P; adb logcat -c
adb push programs/vitamink-film.vpk /sdcard/VitaminK/games/film.vpk
adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/film.vpk -t application/octet-stream -n $P/.MainActivity; sleep 20
shot 21a-film; adb logcat -d -s VitaminK | tail -10
adb pull /sdcard/VitaminK/ux0/data/vitamink-film/results.txt shots/film.txt; cat shots/film.txt; grep -q " 0 failed" shots/film.txt
# text, with the device's own fonts, then with some brought in through the app
text() {
  adb shell am force-stop $P; adb push programs/vitamink-text.vpk /sdcard/VitaminK/games/text.vpk
  adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/text.vpk -t application/octet-stream -n $P/.MainActivity; sleep 12
  shot $1; adb pull /sdcard/VitaminK/ux0/data/vitamink-text/results.txt shots/$1.txt; grep -q " 0 failed" shots/$1.txt; }
text 24-text
serif=$(find /usr/share/fonts -name 'DejaVuSerif.ttf' -o -name 'LiberationSerif-Regular.ttf' | head -1); [ "$serif" ]; mkdir -p 0fonts/sa0/data/font/pvf; cp "$serif" 0fonts/sa0/data/font/pvf/ltn0.pvf; echo no > 0fonts/sa0/data/font/pvf/jpn0.pvf
adb push 0fonts /sdcard/0fonts; adb shell am force-stop $P; adb shell am start -W -n $P/.MainActivity; sleep 5
key DPAD_DOWN DPAD_DOWN DPAD_DOWN DPAD_DOWN DPAD_RIGHT DPAD_RIGHT DPAD_RIGHT; sleep 1; shot 25-home; key BUTTON_A; sleep 2; shot 26-vita-files
key BUTTON_A; sleep 1; shot 27-choose; key DPAD_DOWN BUTTON_A; sleep 1; key BUTTON_A; sleep 4; shot 28-brought-in; adb shell ls /sdcard/VitaminK/sa0/data/font/pvf/ltn0.pvf
text 29-text-own; grep -q "pvf fonts 1" shots/29-text-own.txt
# adding a game, from an archive of our own that's laid out like one
rm -rf addme; mkdir -p addme/VTMK00006; (cd addme/VTMK00006 && unzip -q ../../programs/vitamink-film.vpk && cd .. && zip -qr VTMK00006.zip VTMK00006)
adb shell mkdir -p /sdcard/Download; adb push addme/VTMK00006.zip /sdcard/Download/VTMK00006.zip; adb shell am force-stop $P; adb shell am start -W -n $P/.MainActivity; sleep 5
key DPAD_DOWN DPAD_DOWN DPAD_DOWN DPAD_DOWN DPAD_RIGHT DPAD_RIGHT DPAD_RIGHT DPAD_LEFT DPAD_LEFT; sleep 1; shot 30-home; key BUTTON_A; sleep 2; shot 31-add; key DPAD_DOWN DPAD_DOWN DPAD_DOWN; key BUTTON_A; sleep 5; shot 32-added
adb shell ls -l /sdcard/VitaminK/app/VTMK00006 | tee shots/added.txt; grep -q eboot.bin shots/added.txt || echo "(it wasn't added)"
# and fetching one, from a server on this machine that answers as a Vita's does
mkdir -p vita/ux0/app; cp -r addme/VTMK00006 vita/ux0/app/VTMK00016; python3 "$(dirname "$0")/fetch/server.py" 1337 vita & server=$!
adb shell am force-stop $P; adb shell am start -W -n $P/.MainActivity; sleep 5
for i in 1 2 3 4 5 6; do key DPAD_DOWN; done; key DPAD_RIGHT DPAD_RIGHT DPAD_RIGHT DPAD_LEFT DPAD_LEFT; sleep 1; shot 33-home; key BUTTON_A; sleep 2; key BUTTON_A; sleep 1; shot 34-fetch; key BUTTON_A; sleep 2
adb shell input text 10.0.2.2:1337; sleep 1; shot 35-address; key ENTER; sleep 4; shot 36-vita; key DPAD_DOWN DPAD_DOWN BUTTON_A; sleep 3; shot 37-game; key BUTTON_A; sleep 6; shot 38-fetched
adb shell ls -l /sdcard/VitaminK/app/VTMK00016 | tee shots/fetched.txt; grep -q eboot.bin shots/fetched.txt || echo "(it wasn't fetched)"; kill $server || true
if [ -f RetroBeeb.vpk ]; then
  adb shell am force-stop $P; adb push RetroBeeb.vpk /sdcard/VitaminK/games/RetroBeeb.vpk
  adb shell am start -W -a android.intent.action.VIEW -d file:///sdcard/VitaminK/games/RetroBeeb.vpk -t application/octet-stream -n $P/.MainActivity; sleep 30
  shot 22-retrobeeb; key BUTTON_START; sleep 3; shot 23-retrobeeb-menu; alive
fi
adb logcat -d | grep -E "FATAL|Fatal signal" && exit 1
true
