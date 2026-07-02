#!/usr/bin/env bash
# devloop.sh — rebuild on save, relaunch Ares with the fresh ROM
ARES="/Applications/ares.app/Contents/MacOS/ares"
ROM="hello.z64"

rebuild() {
  if libdragon make; then
    pkill -f "ares.app/Contents/MacOS/ares" 2>/dev/null
    "$ARES" "$ROM" &
  fi
}

rebuild
fswatch -o src/ | while read -r _; do rebuild; done
