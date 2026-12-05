/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One authenticated KeyMint operation over private root-child pipes. */
static int token_session(int fd,int output,uint8_t *signature,size_t *signature_len){
 uint64_t operation=0;uint8_t hat[69]={0},digest[32]={0};int ok=-1;
 if(token_begin_authenticated(fd,&operation,hat))goto done;
 /* Only this fixed readiness marker crosses to the root manager. Operation
  * handle and HAT remain in this helper's memory, never files or IPC replies. */
 if(write(output,"ready\n",6)!=6)goto done;
 struct timespec start,now;clock_gettime(CLOCK_MONOTONIC,&start);size_t got=0;
 while(got<sizeof(digest)){
  clock_gettime(CLOCK_MONOTONIC,&now);
  if(fp_cancelled()||now.tv_sec-start.tv_sec>=10)goto done;
  struct pollfd input={.fd=STDIN_FILENO,.events=POLLIN};int rc=poll(&input,1,100);
  if(rc<0){if(errno==EINTR)continue;goto done;}
  if(!rc)continue;
  ssize_t count=read(STDIN_FILENO,digest+got,sizeof(digest)-got);
  if(count<=0)goto done;got+=(size_t)count;
 }
 ok=token_finish_authenticated(fd,operation,hat,digest,signature,signature_len);
 done:
 if(ok&&operation)abort_operation(fd,operation);
 memset_s(hat,sizeof(hat),0,sizeof(hat));memset_s(digest,sizeof(digest),0,sizeof(digest));return ok;
}

/* Separate operation and HAT for key agreement. A signing receipt cannot
 * authorize this operation, even when both belong to the same physical touch. */
static int token_agreement_session(int fd,int output,uint8_t *secret,size_t *secret_len){
 uint64_t operation=0;uint8_t hat[69]={0},point[65]={0};int ok=-1;
 if(token_begin_for_purpose(fd,&operation,hat,1))goto done;
 if(write(output,"ready\n",6)!=6)goto done;
 struct timespec start,now;clock_gettime(CLOCK_MONOTONIC,&start);size_t got=0;
 while(got<sizeof(point)){
  clock_gettime(CLOCK_MONOTONIC,&now);
  if(fp_cancelled()||now.tv_sec-start.tv_sec>=10)goto done;
  struct pollfd input={.fd=STDIN_FILENO,.events=POLLIN};int rc=poll(&input,1,100);
  if(rc<0){if(errno==EINTR)continue;goto done;}if(!rc)continue;
  ssize_t count=read(STDIN_FILENO,point+got,sizeof(point)-got);
  if(count<=0)goto done;got+=(size_t)count;
 }
 ok=token_finish_agreement(fd,operation,hat,point,secret,secret_len);
 done:
 if(ok&&operation)abort_operation(fd,operation);
 memset_s(hat,sizeof(hat),0,sizeof(hat));memset_s(point,sizeof(point),0,sizeof(point));return ok;
}
