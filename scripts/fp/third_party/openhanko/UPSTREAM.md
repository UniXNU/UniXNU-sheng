# OpenHanko authentication adapter

Source: https://github.com/openhanko/openhanko-macos
Commit: `9b505f4ea8a8bf171e44bd10bfd3e923f394008d`
License: MIT, Copyright (c) 2026 OpenHanko. See LICENSE.

`TokenDriver.swift.reference` is the unmodified upstream source, retained for
review and source comparison; it is not compiled. `OpenHankoAuthOperation.m`
is an Objective-C port of its TokenSession.pinFormat, verifyTemplate,
performSecurePINVerification and PinpadAuthOperation. The current Objective-C
token/reader integration is retained. Both authentication-before-sign and
sign-before-auth are supported. We omit host-PIN fallback because this board
has no PIN authentication path. We add bounded cancellation, error propagation
and a 16-byte one-operation receipt returned by the board reader.

The sheng adapter retains a live KeyMint operation and its operation-bound HAT
in a root helper during VERIFY. SIGN supplies the digest to that same operation.
No upstream RP2350 firmware, software key storage, HID typing, generic unlocked
window or unrelated ECDH capability is imported.
