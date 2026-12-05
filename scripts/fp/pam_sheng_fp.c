/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* sudo-only adapter. Sensor access and hardware signatures belong to the daemon. */
#include <security/pam_appl.h>
#include <security/pam_modules.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uuid/uuid.h>
#include "FingerprintPolicy.h"
static void say(pam_handle_t *pamh) {
    const struct pam_conv *conv=NULL;
    if(pam_get_item(pamh,PAM_CONV,(const void **)&conv)!=PAM_SUCCESS||!conv||!conv->conv)return;
    struct pam_message msg={PAM_TEXT_INFO,"Touch the side fingerprint sensor to authenticate..."};
    const struct pam_message *messages[]={&msg};struct pam_response *response=NULL;
    (void)conv->conv(1,messages,&response,conv->appdata_ptr);
    if(response){free(response->resp);free(response);}
}
PAM_EXTERN int pam_sm_authenticate(pam_handle_t *pamh,int flags,int argc,const char **argv) {
    (void)argc;(void)argv;
    const char *service=NULL,*user=NULL;uid_t owner;
    if(geteuid()!=0||pam_get_item(pamh,PAM_SERVICE,(const void **)&service)!=PAM_SUCCESS||!service||
       (strcmp(service,"sudo")&&strcmp(service,"sudo_local"))||
       access("/var/db/sheng-fp/sudo_disabled",F_OK)==0||
       pam_get_user(pamh,&user,NULL)!=PAM_SUCCESS||!user||fp_owner_uid(&owner))return PAM_IGNORE;
    struct passwd *pw=getpwnam(user);if(!pw||pw->pw_uid!=owner)return PAM_IGNORE;
    struct stat certificate;
    if(lstat("/var/db/sheng-fp/token/authentication.der",&certificate)||
       !fp_owner_metadata(&certificate)||certificate.st_size<=0)return PAM_IGNORE;
    int fd=socket(AF_UNIX,SOCK_STREAM,0);if(fd<0)return PAM_IGNORE;
    struct timeval timeout={60,0};int yes=1;
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
    setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
    struct sockaddr_un address={0};address.sun_family=AF_UNIX;address.sun_len=sizeof(address);
    strlcpy(address.sun_path,"/var/run/org.unixnu.sheng-fingerprint.sock",sizeof(address.sun_path));
    uid_t peer;gid_t group;
    if(connect(fd,(struct sockaddr *)&address,sizeof(address))||getpeereid(fd,&peer,&group)||peer){close(fd);return PAM_IGNORE;}
    uuid_t request;char identifier[37],message[128];uuid_generate_random(request);uuid_unparse_lower(request,identifier);
    int length=snprintf(message,sizeof(message),"[\"verify-sudo\",\"--request\",\"%s\"]\n",identifier);
    if(!(flags&PAM_SILENT))say(pamh);
    size_t sent=0;while(sent<(size_t)length){ssize_t n=write(fd,message+sent,(size_t)length-sent);if(n<0&&errno==EINTR)continue;if(n<=0){close(fd);return PAM_IGNORE;}sent+=(size_t)n;}
    char response[1024];int matched=0;
    for(unsigned frame=0;frame<8;frame++) {
        size_t count=0;
        while(count<sizeof(response)-1){ssize_t n=read(fd,response+count,1);if(n<0&&errno==EINTR)continue;if(n!=1)break;if(response[count++]=='\n')break;}
        response[count]=0;
        if(!strcmp(response,"{\"activity\":true}\n"))continue;
        // Accept only the root broker's exact successful result, never diagnostics.
        matched=!strcmp(response,"{\"result\":\"matched\\n\"}\n");break;
    }
    close(fd);
    return matched?PAM_SUCCESS:PAM_IGNORE;
}
PAM_EXTERN int pam_sm_setcred(pam_handle_t *pamh,int flags,int argc,const char **argv){(void)pamh;(void)flags;(void)argc;(void)argv;return PAM_SUCCESS;}
