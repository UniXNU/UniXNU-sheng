#!/bin/bash
# Build ShengKeyboard.app (run on macOS with Xcode CLT / CI runner)
set -euo pipefail
cd "$(dirname "$0")"
APP="ShengKeyboard.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS"
cp Info.plist "$APP/Contents/Info.plist"
swiftc -O -target arm64-apple-macos13.0 \
  -framework AppKit -framework ApplicationServices \
  main.swift -o "$APP/Contents/MacOS/ShengKeyboard"
codesign --force --deep --sign - "$APP"
echo "Built $APP"
