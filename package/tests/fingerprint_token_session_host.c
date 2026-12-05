/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
static int aborted,finished,begin_failure,finish_failure;
static volatile sig_atomic_t cancelled;
static void cancel_signal(int sig){(void)sig;cancelled=1;}
static int fp_cancelled(void){return cancelled;}
static void abort_operation(int fd,uint64_t op){(void)fd;assert(op==42);aborted++;}
static int token_begin_authenticated(int fd,uint64_t *op,uint8_t hat[69]){(void)fd;*op=42;hat[0]=9;return begin_failure?-1:0;}
static int token_finish_authenticated(int fd,uint64_t op,const uint8_t hat[69],const uint8_t digest[32],uint8_t *sig,size_t *n){
 (void)fd;assert(op==42&&hat[0]==9&&*n>=8);for(unsigned i=0;i<32;i++)assert(digest[i]==i);
 finished++;if(finish_failure)return -1;memset(sig,7,8);*n=8;return 0;
}
static int token_begin_for_purpose(int fd,uint64_t *op,uint8_t hat[69],int agreement){assert(agreement==1);return token_begin_authenticated(fd,op,hat);}
static int token_finish_agreement(int fd,uint64_t op,const uint8_t hat[69],const uint8_t point[65],uint8_t *secret,size_t *n){
 (void)fd;assert(op==42&&hat[0]==9&&*n>=32);for(unsigned i=0;i<65;i++)assert(point[i]==i);
 finished++;if(finish_failure)return -1;memset(secret,7,32);*n=32;return 0;
}
#include "../../scripts/fp/FingerprintTokenSession.h"
static void scenario(int mode,int agreement){
 int input[2],output[2];assert(!pipe(input)&&!pipe(output));pid_t pid=fork();assert(pid>=0);
 if(!pid){
  close(input[1]);close(output[0]);assert(dup2(input[0],STDIN_FILENO)>=0);close(input[0]);
  assert(fcntl(output[1],F_SETNOSIGPIPE,1)==0);
  begin_failure=mode==3;finish_failure=mode==4;signal(SIGALRM,cancel_signal);
  if(mode==2)ualarm(100000,0);
  uint8_t signature[80]={0};size_t n=sizeof(signature);int rc=agreement?token_agreement_session(0,output[1],signature,&n):token_session(0,output[1],signature,&n);
  assert((mode==0)==(rc==0));assert(aborted==(mode==0?0:1));assert(finished==((mode==0||mode==4)?1:0));
  if(mode==0)assert(n==(agreement?32u:8u)&&signature[0]==7);
  close(output[1]);_exit(0);
 }
 close(input[0]);close(output[1]);
 if(mode!=3){char ready[6];size_t count=0;while(count<6){ssize_t n=read(output[0],ready+count,6-count);assert(n>0);count+=(size_t)n;}assert(!memcmp(ready,"ready\n",6));}
 if(mode==0||mode==1||mode==4){uint8_t digest[65];size_t length=agreement?65:32;for(unsigned i=0;i<length;i++)digest[i]=(uint8_t)i;ssize_t sent=mode==1?16:(ssize_t)length;assert(write(input[1],digest,(size_t)sent)==sent);}
 if(mode!=2&&mode!=5)close(input[1]);
 int status=0;assert(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
 if(mode==2||mode==5)close(input[1]);close(output[0]);
}
int main(void){for(int agreement=0;agreement<=1;agreement++)for(int mode=0;mode<=5;mode++)scenario(mode,agreement);puts("PASS signing and agreement session real pipes: success, truncated digest/EOF, cancellation, BEGIN failure, FINISH failure, idle expiry; abort once on failure. KeyMint/FPC are simulated.");return 0;}
