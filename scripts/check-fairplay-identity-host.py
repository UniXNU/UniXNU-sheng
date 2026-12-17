#!/usr/bin/env python3
"""Host ASan/UBSan verification for FairPlayIdentity.h and the gates of FairPlayIdentity.cpp (FairPlay-only identity)."""
import hashlib
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
ALPHABET = '0123456789ABCDEFGHJKLMNPQRSTUVWXYZ'

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "FairPlayIdentity.h"

static const char kBundle[] = "com.apple.driver.FairPlayIOKit";

int main(int argc, char **argv) {
    (void)argc;
    /* Only the four keys are wanted. */
    assert(sheng_fp_key_wanted("serial-number"));
    assert(sheng_fp_key_wanted("mlb-serial-number"));
    assert(sheng_fp_key_wanted("unique-device-id"));
    assert(sheng_fp_key_wanted("product-id"));
    assert(!sheng_fp_key_wanted("board-id"));
    assert(!sheng_fp_key_wanted("serial-number "));
    assert(!sheng_fp_key_wanted("IOPlatformSerialNumber"));
    assert(!sheng_fp_key_wanted(""));
    assert(!sheng_fp_key_wanted(NULL));

    /* Public platform identity exposes only root serial-number and mlb-serial-number when platform-serial=1; product-id/unique-device-id stay private. */
    assert(sheng_fp_public_serial("serial-number", 1, 1) == 1);
    assert(sheng_fp_public_serial("serial-number", 1, 0) == 0);
    assert(sheng_fp_public_serial("serial-number", 0, 1) == 0);
    assert(sheng_fp_public_mlb("mlb-serial-number", 1, 1) == 1);
    assert(sheng_fp_public_mlb("mlb-serial-number", 1, 0) == 0);
    assert(sheng_fp_public_mlb("mlb-serial-number", 0, 1) == 0);
    assert(sheng_fp_public_mlb("serial-number", 1, 1) == 0);
    assert(sheng_fp_public_mlb("product-id", 1, 1) == 0);
    assert(sheng_fp_public_mlb("unique-device-id", 1, 1) == 0);
    assert(sheng_fp_public_serial("product-id", 1, 1) == 0);
    assert(sheng_fp_public_serial("product-id", 0, 1) == 0);
    assert(sheng_fp_public_serial("unique-device-id", 1, 1) == 0);
    assert(sheng_fp_public_serial("unique-device-id", 0, 1) == 0);
    assert(sheng_fp_public_serial("IOPlatformSerialNumber", 1, 1) == 0);
    assert(sheng_fp_public_serial(NULL, 1, 1) == 0);
    assert(sheng_fp_public_mlb(NULL, 1, 1) == 0);

    /* Only FairPlayIOKit gets an answer; serial-number and mlb-serial-number only on the device-tree root. */
    char name[64];
    memset(name, 0, sizeof name);
    memcpy(name, kBundle, sizeof kBundle);
    assert(sheng_fp_answer_for("serial-number", 1, name, sizeof name) == SHENG_FP_SERIAL);
    assert(sheng_fp_answer_for("serial-number", 0, name, sizeof name) == SHENG_FP_NONE);
    assert(sheng_fp_answer_for("mlb-serial-number", 1, name, sizeof name) == SHENG_FP_MLB);
    assert(sheng_fp_answer_for("mlb-serial-number", 0, name, sizeof name) == SHENG_FP_NONE);
    assert(sheng_fp_answer_for("unique-device-id", 0, name, sizeof name) == SHENG_FP_DEVICE_ID);
    assert(sheng_fp_answer_for("unique-device-id", 1, name, sizeof name) == SHENG_FP_DEVICE_ID);
    assert(sheng_fp_answer_for("product-id", 0, name, sizeof name) == SHENG_FP_PRODUCT_ID);
    assert(sheng_fp_answer_for("product-id", 1, name, sizeof name) == SHENG_FP_PRODUCT_ID);
    assert(sheng_fp_answer_for("product-name", 0, name, sizeof name) == SHENG_FP_NONE);
    /* K114cAP's 20-byte product id, which FairPlayIOKit::GetProductID requires (cd43: FairPlay's only miss). */
    static const uint8_t k114c[SHENG_FP_PRODUCT_ID_BYTES] = {0xd7, 0xd8, 0xc5, 0x29, 0xda, 0x92, 0xe0, 0x37, 0xb5, 0xc4,
                                                            0xef, 0x4d, 0x7b, 0x51, 0x76, 0x5b, 0x65, 0x7f, 0x1d, 0xe5};
    assert(SHENG_FP_PRODUCT_ID_BYTES == 20);
    assert(memcmp(sheng_fp_product_id, k114c, sizeof k114c) == 0);
    assert(sheng_fp_answer_for("serial-number", 1, NULL, 64) == SHENG_FP_NONE);
    assert(sheng_fp_answer_for(NULL, 1, name, sizeof name) == SHENG_FP_NONE);
    const char *others[] = {"com.apple.driver.FairPlayIOKitX", "com.apple.driver.FairPlayIOKi", "com.apple.kernel",
                            "com.apple.driver.AppleARMPlatform", ""};
    for (unsigned i = 0; i < sizeof others / sizeof others[0]; ++i) {
        memset(name, 0, sizeof name);
        strcpy(name, others[i]);
        assert(sheng_fp_answer_for("serial-number", 1, name, sizeof name) == SHENG_FP_NONE);
        assert(sheng_fp_answer_for("unique-device-id", 0, name, sizeof name) == SHENG_FP_NONE);
        assert(sheng_fp_answer_for("product-id", 0, name, sizeof name) == SHENG_FP_NONE);
    }
    /* A bundle name without a NUL inside its buffer is not read past the end. */
    char full[64];
    memset(full, 'a', sizeof full);
    assert(sheng_fp_answer_for("serial-number", 1, full, sizeof full) == SHENG_FP_NONE);
    /* The prefix of a longer, unterminated name does not match either. */
    memset(full, 'x', sizeof full);
    memcpy(full, kBundle, sizeof kBundle - 1);
    assert(sheng_fp_answer_for("serial-number", 1, full, sizeof full) == SHENG_FP_NONE);
    assert(sheng_fp_answer_for("serial-number", 1, full, sizeof kBundle - 1) == SHENG_FP_NONE);

    /* Values from a digest: print them for the Python side to compare. */
    uint8_t digest[32];
    for (unsigned i = 0; i < 32; ++i) digest[i] = (uint8_t)(i * 37u + 11u);
    uint8_t serial[SHENG_FP_SERIAL_BYTES], mlb[SHENG_FP_MLB_BYTES], id[SHENG_FP_DEVICE_ID_BYTES];
    memset(serial, 0xee, sizeof serial);
    memset(mlb, 0xee, sizeof mlb);
    memset(id, 0xee, sizeof id);
    sheng_fp_serial_from_digest(digest, serial);
    sheng_fp_mlb_from_digest(digest, mlb);
    sheng_fp_device_id_from_digest(digest, id);
    for (unsigned i = 0; i < sizeof serial; ++i) printf("%02x", serial[i]);
    printf(" ");
    for (unsigned i = 0; i < sizeof id; ++i) printf("%02x", id[i]);
    printf(" ");
    for (unsigned i = 0; i < sizeof mlb; ++i) printf("%02x", mlb[i]);
    printf("\n");
    (void)argv;
    return 0;
}
'''


def require(cond: bool, what: str) -> None:
    if not cond:
        raise SystemExit(f'FAIL: {what}')


def main() -> None:
    source = (PACKAGE / 'FairPlayIdentity.cpp').read_text()
    # The kernel side answers only inside its gates, in this order of cost.
    for marker in ('extern "C" OSObject *unixnu_dt_property_fallback(',
                   'extern "C" void sheng_fp_publish_platform_properties(',
                   'sheng_fp_key_wanted(key)', 'preemption_enabled()',
                   'sheng_fp_public_serial(key,', 'sheng_fp_public_mlb(key,', '"platform-serial"',
                   'OSSymbol::withCString("mlb-serial-number")',
                   'OSKextGetLoadedKextSummaryForAddress(caller, &summary)', 'sheng_fp_answer_for(key,',
                   'OSDynamicCast(IOPlatformExpertDevice, entry)', '"fp-identity"', 'SecureDTLookupEntry(',
                   '"unique-chip-id"', 'OSCompareAndSwapPtr(', 'SHA256_Final(', 'sheng_fp_product_id,'):
        require(marker in source, f'FairPlayIdentity.cpp lacks {marker!r}')
    fallback = source[source.index('extern "C" OSObject *unixnu_dt_property_fallback('):]
    order = [fallback.index(m) for m in ('sheng_fp_key_wanted(key)', 'enabled()',
                                         'sheng_fp_public_serial(key,',
                                         'sheng_fp_public_mlb(key,',
                                         'preemption_enabled()',
                                         'OSKextGetLoadedKextSummaryForAddress(caller, &summary)')]
    require(order == sorted(order), 'FairPlayIdentity.cpp checks key, enabled, public serial/mlb, preemption, then kext summary')
    require('IOLog(' not in source and 'fromPath(' not in source, 'FairPlayIdentity.cpp must not log or take the registry lock')
    aes_probe = (PACKAGE / 'SoftwareAesProbe.cpp').read_text()
    require('sheng_fp_publish_platform_properties();' in aes_probe, 'SoftwareAesProbe.cpp must publish platform serial/mlb')
    build = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text()
    for marker in ("compile_cpp(KITS / 'FairPlayIdentity.cpp', AES_OUT / 'FairPlayIdentity.o'",
                   "AES_OUT / 'FairPlayIdentity.o']", "KITS / 'FairPlayIdentity.cpp', KITS / 'FairPlayIdentity.h'"):
        require(marker in build, f'build-gop-legacy-display-27.py lacks {marker!r}')

    with tempfile.TemporaryDirectory(prefix='sheng-fp-identity-') as tmp_s:
        tmp = Path(tmp_s)
        src, binary = tmp / 'fp_identity_test.c', tmp / 'fp_identity_test'
        src.write_text(TEST)
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-I{PACKAGE}', str(src), '-o', str(binary)], check=True)
        out = subprocess.run([str(binary)], check=True, capture_output=True, text=True).stdout.split()
    digest = bytes((i * 37 + 11) & 0xff for i in range(32))
    serial = bytes(ALPHABET[b % len(ALPHABET)].encode()[0] for b in digest[:10]) + bytes(22)
    mlb = bytes(ALPHABET[b % len(ALPHABET)].encode()[0] for b in digest[:17]) + bytes(15)
    require(out[0] == serial.hex(), f'serial {out[0]} != {serial.hex()}')
    require(out[1] == digest[:16].hex(), f'device id {out[1]} != {digest[:16].hex()}')
    require(out[2] == mlb.hex(), f'mlb {out[2]} != {mlb.hex()}')
    require(all(c in ALPHABET for c in serial[:10].decode()), 'serial alphabet')
    require(all(c in ALPHABET for c in mlb[:17].decode()), 'mlb alphabet')
    # The labels the kernel hashes with the chip ID, as SoftwareAES does for its keys.
    header = (PACKAGE / 'FairPlayIdentity.h').read_text()
    for label in ('"UniXNU FairPlay serial-number"', '"UniXNU FairPlay mlb-serial-number"', '"UniXNU FairPlay unique-device-id"'):
        require(label in header, f'FairPlayIdentity.h lacks the label {label}')
    sample = hashlib.sha256(b'UniXNU FairPlay serial-number' + (0x1122334455667788).to_bytes(8, 'little')).digest()
    require(len(sample) == 32, 'SHA-256 length')
    print('PASS: FairPlayIdentity.h key and caller gates (root serial/mlb, FairPlayIOKit-only device-id/product-id, bounded '
          'bundle names), serial/mlb/device id from the digest under ASan and UBSan; FairPlayIdentity.cpp gate order; '
          'built on macOS by build-gop-legacy-display-27.py')


if __name__ == '__main__':
    main()
