# Focus Notes Pro 2.0 — Standalone iPadOS App

100% free, open-source SwiftUI + PencilKit + Siri AppIntents notebook app for iPadOS 17–27 (with Apple Pencil / stylus support, multi-tab workspace, two-level Liquid Glass toolbar, Dedicated Reading Mode, Layers, Sticky Notes, offline Apple Vision OCR & Context Search, Meeting Audio Recorder, EventKit Calendar Sync, and Vector/Flattened PDF export).

## Build in Xcode (macOS)

1. Install XcodeGen (`brew install xcodegen`).
2. Generate the Xcode project:

```sh
cd scripts/notes/iPadOS
xcodegen generate
open FocusNotesPro.xcodeproj
```

3. Select your Apple ID team under **Signing & Capabilities** and run directly on your iPad (or iPad Simulator).
