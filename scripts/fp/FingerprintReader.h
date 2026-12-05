/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#import <Foundation/Foundation.h>
// VERIFY prepares one authenticated KeyMint operation. SIGN finishes it once.
void sheng_fp_reader_start(BOOL (^ _Nonnull verify)(void),
    NSData * _Nullable (^ _Nonnull signDigest)(NSData * _Nonnull),
    void (^ _Nonnull cancel)(void));

void sheng_fp_reader_start_with_agreement(BOOL (^ _Nonnull verify)(void),
    NSData * _Nullable (^ _Nonnull signDigest)(NSData * _Nonnull),
    BOOL (^ _Nonnull verifyAgreement)(void),
    NSData * _Nullable (^ _Nonnull agree)(NSData * _Nonnull),
    void (^ _Nonnull cancel)(void));
