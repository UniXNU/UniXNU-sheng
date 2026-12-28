/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include "../../drivers/NativeTouchID/FingerprintPolicy.h"
int main(void) {
    uid_t uid=0;
    assert(!fp_owner_parse("501\n",&uid) && uid==501);
    assert(!fp_owner_parse("502",&uid) && uid==502);
    const char *bad[]={"0","-1","501\njunk","","501x"," 501","4294967295","9999999999999999999999999"};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];++i) assert(fp_owner_parse(bad[i],&uid));
    struct stat st={0};st.st_mode=S_IFREG|0600;st.st_uid=0;st.st_nlink=1;
    assert(fp_owner_metadata(&st));st.st_mode=S_IFREG|0644;assert(!fp_owner_metadata(&st));
    st.st_mode=S_IFREG|0600;st.st_uid=501;assert(!fp_owner_metadata(&st));
    st.st_uid=0;st.st_nlink=2;assert(!fp_owner_metadata(&st));
    st.st_nlink=1;st.st_mode=S_IFLNK|0600;assert(!fp_owner_metadata(&st));
    puts("PASS fingerprint policy: owner UID parsing, root/private/regular/single-link policy metadata");
}
