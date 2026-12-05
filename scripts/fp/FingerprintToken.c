/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Device-owned QSEE token backend. No private key is created in normal world. */
#define main sheng_fingerprint_cli_main
#include "../sheng-fp-cli.c"
#undef main
#include <Security/Security.h>
#include <CommonCrypto/CommonDigest.h>
#include <sys/sysctl.h>
#include <poll.h>
#define TOKEN_DIR "/var/db/sheng-fp/token"
#define TOKEN_BLOB TOKEN_DIR "/authentication.blob"
#define TOKEN_PUBLIC TOKEN_DIR "/authentication.spki"
#define AGREEMENT_BLOB TOKEN_DIR "/key-management.blob"
#define AGREEMENT_PUBLIC TOKEN_DIR "/key-management.spki"
#define TOKEN_MAX 16384u
#define KM_GENERATE 0x2108u
#define KM_EXPORT 0x210cu
#define KM_BEGIN 0x210fu
#define KM_FINISH 0x2112u
#define KM_ABORT 0x2113u
#define KM_CONFIGURE 0x2116u

static void enc_uint(CborEnc *e,uint64_t v){cbor_put_head(e,0,v);}
static void enc_tag(CborEnc *e,uint32_t tag){int64_t v=(int32_t)tag;cbor_put_head(e,v<0?1:0,v<0?(uint64_t)(-1-v):(uint64_t)v);}
static int skip_value(CborDec *d,unsigned depth){
 uint8_t m;uint64_t n;if(depth>12||cbor_read_head(d,&m,&n))return -1;
 if(m==2||m==3){if(n>d->len-d->pos)return -1;d->pos+=(size_t)n;}
 else if(m==4||m==5){if(n>256)return -1;for(uint64_t i=0;i<n*(m==5?2u:1u);i++)if(skip_value(d,depth+1))return -1;}
 else if(m==6){if(skip_value(d,depth+1))return -1;}
 else if(m!=0&&m!=1&&m!=7)return -1;
 return 0;
}
static int find_value(const uint8_t *b,size_t n,uint64_t wanted,uint8_t kind,uint8_t *out,size_t *length,uint64_t *integer){
 CborDec d={b,n,0};uint8_t m;uint64_t count;
 if(cbor_read_head(&d,&m,&count)||m!=5||count>256)return -1;
 int found=0;
 for(uint64_t i=0;i<count;i++){
  uint8_t km,vm;uint64_t k,v;if(cbor_read_head(&d,&km,&k)||km!=0)return -1;
  size_t start=d.pos;if(cbor_read_head(&d,&vm,&v))return -1;
  if(k==wanted){
   if(found++||vm!=kind)return -1;
   if(kind==0){if(integer)*integer=v;}
   else if(kind==2){if(!length||v>*length||v>d.len-d.pos)return -1;memcpy(out,d.buf+d.pos,(size_t)v);*length=(size_t)v;}
  }
  d.pos=start;if(skip_value(&d,0))return -1;
 }
 return found==1?0:-1;
}
static int extract_genkey_blob(const uint8_t *b,size_t n,uint8_t *out,size_t *length){
 CborDec d={b,n,0};uint8_t m;uint64_t count;
 if(cbor_read_head(&d,&m,&count))return -1;
 if(m==5)return find_value(b,n,23,2,out,length,NULL);
 /* KeyMint GENERATE (0x310fc) returns the full 5-element CBOR array
  * [KMDK, u1, u2, keyCharacteristics, encryptedKey], which deserializeKeyBlob
  * (0x30dcc) expects verbatim as the opaque keyblob in EXPORT and BEGIN. */
 if(m!=4||count<5||count>16||!length||n>*length)return -1;
 memcpy(out,b,n);*length=n;
 return 0;
}
static int key_read(const char *path,uint8_t *data,size_t *size){
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return -1;
 struct stat st;int ok=fstat(fd,&st)==0&&fp_owner_metadata(&st)&&st.st_size>0&&(uint64_t)st.st_size<=*size;
 ssize_t got=ok?read(fd,data,(size_t)st.st_size):-1;close(fd);
 if(!ok||got!=st.st_size)return -1;*size=(size_t)got;return 0;
}
static int key_write(const char *path,const uint8_t *data,size_t size){
 if(mkdir(TOKEN_DIR,0700)&&errno!=EEXIST)return -1;
 struct stat st;if(lstat(TOKEN_DIR,&st)||!S_ISDIR(st.st_mode)||st.st_uid||st.st_mode&077)return -1;
 return sheng_fp_db_store(path,data,(uint32_t)size);
}
static int km_call_cbor(int fd,uint32_t cmd,CborEnc *e,uint8_t *response,size_t *length){
 if(e->err||e->pos>SHENG_FP_KM_MAX_CMD_BYTES-4)return -1;
 uint8_t request[SHENG_FP_KM_MAX_CMD_BYTES],raw[SHENG_FP_KM_MAX_CMD_BYTES];uint32_t n=0;int32_t rc=-1;
 sheng_fp_put_le32(request,cmd);memcpy(request+4,e->buf,e->pos);
 if(km_transact(fd,request,(uint32_t)e->pos+4,raw,sizeof(raw),&n,&rc)||rc||n<8){fprintf(stderr,"KeyMint transport cmd=0x%x rc=%d bytes=%u\n",cmd,rc,n);return -1;}
 int32_t status=(int32_t)sheng_fp_get_le32(raw);uint32_t cb=sheng_fp_get_le32(raw+4);
 if(status||cb>n-8||cb>*length||!cb){fprintf(stderr,"KeyMint command=0x%x status=%d cbor=%u bytes=%u\n",cmd,status,cb,n);return -1;}
 memcpy(response,raw+8,cb);*length=cb;return 0;
}
static void param_uint(CborEnc *e,uint32_t tag,uint64_t value){enc_tag(e,tag);enc_uint(e,value);}
static int token_configure(int fd){
 /* CONFIGURE changes per-instance TA RAM, not boot state or persistent keys.
  * Report the running macOS version. macOS has no Android system/vendor SPL:
  * zero means unavailable, never a fabricated Android patch-level claim.
  * This identity is not an Android attestation identity. */
 char version[64]={0};size_t size=sizeof(version);unsigned major=0,minor=0,patch=0;char extra=0;
 if(sysctlbyname("kern.osproductversion",version,&size,NULL,0)||size==0||size>=sizeof(version)){
  fprintf(stderr,"KeyMint configuration: macOS product version unavailable\n");return -1;
 }
 int fields=sscanf(version,"%u.%u.%u%c",&major,&minor,&patch,&extra);
 if((fields!=2&&fields!=3)||major==0||major>99||minor>99||patch>99){fprintf(stderr,"KeyMint configuration: invalid product version\n");return -1;}
 uint8_t request[128],response[4096];uint32_t n=0;int32_t rc=-1;
 sheng_fp_put_le32(request,KM_CONFIGURE);CborEnc e={request+4,sizeof(request)-4,0,0};
 cbor_put_head(&e,5,4);enc_uint(&e,22);enc_uint(&e,3);
 param_uint(&e,0x300002c1u,major*10000u+minor*100u+patch);
 param_uint(&e,0x300002c2u,0);param_uint(&e,0x300002ceu,0);
 if(e.err||km_transact(fd,request,(uint32_t)e.pos+4,response,sizeof(response),&n,&rc)||rc||n<4){fprintf(stderr,"KeyMint CONFIGURE transport rc=%d bytes=%u\n",rc,n);return -1;}
 int32_t status=(int32_t)sheng_fp_get_le32(response);
 if(status){fprintf(stderr,"KeyMint CONFIGURE status=%d\n",status);return -1;}
 return 0;
}
static int fp_hat_for_challenge(int fd,uint64_t challenge,uint8_t hat[69]){
 if(ensure_bio_ready(fd,DEFAULT_DB_PATH)||provision_hat(fd,0))return -1;
 uint8_t request[0x80];int32_t rc=-1;
 sheng_fp_pack_ta_cmd(request,sizeof(request),3,1,sizeof(request));put_le64(request+0x10,challenge);
 if(fp_send_ta(fd,request,sizeof(request),&rc)||rc)return -1;
 if(cmd_identify(fd,15000,DEFAULT_DB_PATH))return -1;
 sheng_fp_pack_ta_cmd(request,sizeof(request),3,4,sizeof(request));sheng_fp_put_le32(request+0x14,69);
 if(fp_send_ta(fd,request,sizeof(request),&rc)||rc){fprintf(stderr,"FPC authentication token failed: %d\n",rc);return -1;}
 memcpy(hat,request+0x18,69);uint8_t nonzero=0;for(unsigned i=37;i<69;i++)nonzero|=hat[i];
 if(hat[0]||get_le64(hat+1)!=challenge||!get_le64(hat+9)||!nonzero){fprintf(stderr,"FPC returned an invalid or unbound hardware auth token\n");return -1;}
 return 0;
}
static void enc_hat(CborEnc *e,const uint8_t hat[69]){
 /* Original KM parseFinishInputs at 0x358a8 requires exactly 69 bytes. */
 enc_tag(e,0x900003eau);cbor_put_bstr(e,hat,69);
}
static void abort_operation(int fd,uint64_t operation){
 uint8_t buf[32],rsp[256];CborEnc e={buf,sizeof(buf),0,0};size_t len=sizeof(rsp);
 cbor_put_head(&e,5,1);enc_uint(&e,34);enc_uint(&e,operation);(void)km_call_cbor(fd,KM_ABORT,&e,rsp,&len);
}
/* BEGIN/authenticate do not depend on the digest. The HAT is tied to this
 * live KM operation; FINISH supplies exactly one digest to that operation. */
static int token_begin_for_purpose(int fd,uint64_t *operation,uint8_t hat[69],int agreement){
 uint8_t blob[TOKEN_MAX],buf[SHENG_FP_KM_MAX_CMD_BYTES],rsp[SHENG_FP_KM_MAX_CMD_BYTES];size_t blob_len=sizeof(blob),n=sizeof(rsp);
 *operation=0;
 if(key_read(agreement?AGREEMENT_BLOB:TOKEN_BLOB,blob,&blob_len))return -1;
 CborEnc e={buf,sizeof(buf),0,0};
 cbor_put_head(&e,5,agreement?3:4);enc_uint(&e,22);enc_uint(&e,agreement?1:2);
 param_uint(&e,0x20000001u,agreement?6:2);if(!agreement)param_uint(&e,0x20000005u,0);
 enc_uint(&e,23);cbor_put_bstr(&e,blob,blob_len);
 if(km_call_cbor(fd,KM_BEGIN,&e,rsp,&n))return -1;
 if(find_value(rsp,n,34,0,NULL,NULL,operation)||!*operation)return -1;
 if(fp_hat_for_challenge(fd,*operation,hat)||fp_cancelled())return -1;
 return 0;
}
static int token_begin_authenticated(int fd,uint64_t *operation,uint8_t hat[69]){return token_begin_for_purpose(fd,operation,hat,0);}
static int token_finish_authenticated(int fd,uint64_t operation,const uint8_t hat[69],const uint8_t digest[32],uint8_t *signature,size_t *signature_len){
 uint8_t buf[SHENG_FP_KM_MAX_CMD_BYTES],rsp[SHENG_FP_KM_MAX_CMD_BYTES];size_t n=sizeof(rsp);
 if(fp_cancelled())return -1;
 CborEnc e={buf,sizeof(buf),0,0};
 cbor_put_head(&e,5,5);enc_uint(&e,34);enc_uint(&e,operation);
 enc_uint(&e,22);enc_uint(&e,1);enc_hat(&e,hat);
 enc_uint(&e,35);cbor_put_bstr(&e,digest,32);enc_uint(&e,38);cbor_put_bstr(&e,digest,0);
 if(km_call_cbor(fd,KM_FINISH,&e,rsp,&n))return -1;
 return find_value(rsp,n,36,2,signature,signature_len,NULL);
}
/* CTK provides an ANSI X9.63 point. KeyMint agreement consumes DER SPKI.
 * Validate the point before sending it to the TA; only a 32-byte raw secret is
 * accepted. Never log or persist the result. */
static int token_finish_agreement(int fd,uint64_t operation,const uint8_t hat[69],const uint8_t point[65],uint8_t *secret,size_t *secret_len){
 static const uint8_t prefix[]={0x30,0x59,0x30,0x13,0x06,0x07,0x2a,0x86,0x48,0xce,0x3d,0x02,0x01,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x03,0x01,0x07,0x03,0x42,0};
 if(fp_cancelled()||point[0]!=4)return -1;
 CFDataRef raw=CFDataCreate(NULL,point,65);int bits=256;
 CFNumberRef size=CFNumberCreate(NULL,kCFNumberIntType,&bits);
 const void *keys[]={kSecAttrKeyType,kSecAttrKeyClass,kSecAttrKeySizeInBits};
 const void *values[]={kSecAttrKeyTypeECSECPrimeRandom,kSecAttrKeyClassPublic,size};
 CFDictionaryRef attrs=CFDictionaryCreate(NULL,keys,values,3,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
 SecKeyRef peer=SecKeyCreateWithData(raw,attrs,NULL);CFRelease(raw);CFRelease(attrs);CFRelease(size);
 if(!peer)return -1;CFRelease(peer);
 uint8_t spki[91],buf[1024],rsp[4096];memcpy(spki,prefix,sizeof(prefix));memcpy(spki+sizeof(prefix),point,65);
 CborEnc e={buf,sizeof(buf),0,0};size_t n=sizeof(rsp);
 cbor_put_head(&e,5,5);enc_uint(&e,34);enc_uint(&e,operation);enc_uint(&e,22);enc_uint(&e,1);enc_hat(&e,hat);
 enc_uint(&e,35);cbor_put_bstr(&e,spki,sizeof(spki));enc_uint(&e,38);cbor_put_bstr(&e,spki,0);
 int rc=km_call_cbor(fd,KM_FINISH,&e,rsp,&n);
 if(!rc)rc=find_value(rsp,n,36,2,secret,secret_len,NULL);
 if(!rc&&*secret_len!=32)rc=-1;
 memset_s(rsp,sizeof(rsp),0,sizeof(rsp));return rc;
}
static int token_sign(int fd,const uint8_t digest[32],uint8_t *signature,size_t *signature_len){
 uint64_t operation=0;uint8_t hat[69]={0};int ok=-1;
 if(token_begin_authenticated(fd,&operation,hat)==0)
  ok=token_finish_authenticated(fd,operation,hat,digest,signature,signature_len);
 if(ok&&operation)abort_operation(fd,operation);
 memset_s(hat,sizeof(hat),0,sizeof(hat));return ok;
}
#include "FingerprintTokenSession.h"
static int token_provision(int fd,int agreement){
 const char *blob_path=agreement?AGREEMENT_BLOB:TOKEN_BLOB;
 uint8_t existing[TOKEN_MAX];size_t existing_size=sizeof(existing);
 if(key_read(blob_path,existing,&existing_size)==0){fprintf(stderr,"Existing token key retained\n");return 0;}
 if(access(blob_path,F_OK)==0){fprintf(stderr,"Unsafe token key; refusing replacement\n");return -1;}
 uint8_t hat[69];uint64_t challenge=0;arc4random_buf(&challenge,sizeof(challenge));if(!challenge)challenge=1;
 if(fp_hat_for_challenge(fd,challenge,hat))return -1;
 if(fp_cancelled()){memset_s(hat,sizeof(hat),0,sizeof(hat));return -1;}
 uint64_t sid=get_le64(hat+9);
 uint8_t buf[1024],rsp[SHENG_FP_KM_MAX_CMD_BYTES],blob[TOKEN_MAX];size_t n=sizeof(rsp),blob_len=sizeof(blob);
 CborEnc e={buf,sizeof(buf),0,0};
 cbor_put_head(&e,5,agreement?7:8);enc_uint(&e,22);enc_uint(&e,agreement?6:7);
 param_uint(&e,0x20000001u,agreement?6:2);
 param_uint(&e,0x10000002u,3);param_uint(&e,0x30000003u,256);param_uint(&e,0x1000000au,1);
 if(!agreement)param_uint(&e,0x20000005u,0);
 param_uint(&e,0xa00001f6u,sid);
 param_uint(&e,0x100001f8u,2); /* fingerprint, per operation; no NO_AUTH_REQUIRED */
 memset_s(hat,sizeof(hat),0,sizeof(hat));
 if(km_call_cbor(fd,KM_GENERATE,&e,rsp,&n))return -1;
 if(extract_genkey_blob(rsp,n,blob,&blob_len)||!blob_len){fprintf(stderr,"KeyMint GENERATE unexpected CBOR response (len=%zu head=0x%02x)\n",n,n?rsp[0]:0);return -1;}
 if(key_write(blob_path,blob,blob_len)){fprintf(stderr,"Failed to store KeyMint key blob (%zu bytes)\n",blob_len);return -1;}
 fprintf(stderr,"KeyMint generated protected EC P-256 authentication key (%zu-byte opaque blob)\n",blob_len);
 return 0;
}
static int token_export(int fd,uint8_t *public_key,size_t *size,int agreement){
 uint8_t blob[TOKEN_MAX],buf[SHENG_FP_KM_MAX_CMD_BYTES],rsp[SHENG_FP_KM_MAX_CMD_BYTES];size_t blob_len=sizeof(blob),n=sizeof(rsp);
 if(key_read(agreement?AGREEMENT_BLOB:TOKEN_BLOB,blob,&blob_len)){fprintf(stderr,"Missing or unsafe KeyMint key blob\n");return -1;}
 CborEnc e={buf,sizeof(buf),0,0};cbor_put_head(&e,5,3);enc_uint(&e,22);enc_uint(&e,0);enc_uint(&e,23);cbor_put_bstr(&e,blob,blob_len);enc_uint(&e,24);enc_uint(&e,0);
 if(km_call_cbor(fd,KM_EXPORT,&e,rsp,&n))return -1;
 if(find_value(rsp,n,36,2,public_key,size,NULL)){fprintf(stderr,"KeyMint EXPORT unexpected CBOR response (len=%zu head=0x%02x)\n",n,n?rsp[0]:0);return -1;}
 if(key_write(agreement?AGREEMENT_PUBLIC:TOKEN_PUBLIC,public_key,*size)){fprintf(stderr,"Failed to store KeyMint public key (%zu bytes)\n",*size);return -1;}
 return 0;
}
int main(int argc,char **argv){
 fp_install_cancel_signals();
 if(geteuid()!=0||argc<2||argc>3)return 2;
 if(strcmp(argv[1],"provision")&&strcmp(argv[1],"public")&&strcmp(argv[1],"sign")&&strcmp(argv[1],"session")&&strcmp(argv[1],"provision-agreement")&&strcmp(argv[1],"public-agreement")&&strcmp(argv[1],"session-agreement"))return 2;
 uint8_t digest[32];if(!strcmp(argv[1],"sign")){
  if(argc!=3||strlen(argv[2])!=64)return 2;
  for(unsigned i=0;i<32;i++){unsigned v=0;for(unsigned j=0;j<2;j++){char c=argv[2][2*i+j];unsigned d;if(c>='0'&&c<='9')d=(unsigned)(c-'0');else if(c>='a'&&c<='f')d=(unsigned)(c-'a'+10);else if(c>='A'&&c<='F')d=(unsigned)(c-'A'+10);else return 2;v=v*16+d;}digest[i]=(uint8_t)v;}
 }
 int output=dup(STDOUT_FILENO);if(output<0||fcntl(output,F_SETNOSIGPIPE,1)<0)return 1;dup2(STDERR_FILENO,STDOUT_FILENO);
 int lock=fp_operation_lock();if(lock<0)return 1;int fd=fp_open();if(fd<0){close(lock);return 1;}
 int result=-1;uint8_t data[TOKEN_MAX];size_t n=sizeof(data);
 if(token_configure(fd)){close(fd);close(lock);return 1;}
 if(!strcmp(argv[1],"provision"))result=token_provision(fd,0);
 else if(!strcmp(argv[1],"provision-agreement"))result=token_provision(fd,1);
 else if(!strcmp(argv[1],"public"))result=token_export(fd,data,&n,0);
 else if(!strcmp(argv[1],"public-agreement"))result=token_export(fd,data,&n,1);
 else if(!strcmp(argv[1],"session-agreement"))result=argc==2?token_agreement_session(fd,output,data,&n):-1;
 else if(!strcmp(argv[1],"session"))result=argc==2?token_session(fd,output,data,&n):-1;
 else result=token_sign(fd,digest,data,&n);
 close(fd);close(lock);fflush(stdout);dup2(output,STDOUT_FILENO);close(output);
 if(result)return 1;
 if(!strcmp(argv[1],"provision")||!strcmp(argv[1],"provision-agreement")){puts("{\"status\":\"key-generated\",\"private_key\":\"QSEE-KeyMint\"}");return 0;}
 // Hex avoids a shell or an additional base64 parser at the privilege boundary.
 for(size_t i=0;i<n;i++)printf("%02x",data[i]);putchar('\n');memset_s(data,sizeof(data),0,sizeof(data));return 0;
}
