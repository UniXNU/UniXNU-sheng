/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengAudioOob.h"
#include "../ShengCs35Halo.h"
static unsigned checks;
#define CHECK(x) do {++checks;if (!(x)) {fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}} while (0)
static void be(uint8_t *p,uint32_t w) {p[0]=(uint8_t)(w>>24);p[1]=(uint8_t)(w>>16);p[2]=(uint8_t)(w>>8);p[3]=(uint8_t)w;}
static void le(uint8_t *p,uint32_t w) {p[0]=(uint8_t)w;p[1]=(uint8_t)(w>>8);p[2]=(uint8_t)(w>>16);p[3]=(uint8_t)(w>>24);}
static uint8_t table[68];
static void table_init(void) {
    memset(table,0,sizeof table);be(table+12,0x1820d6);be(table+16,0x10300);
    be(table+20,100);be(table+24,100);be(table+28,40);be(table+32,20);be(table+36,1);
    be(table+40,0x5f210);be(table+44,0x60603);be(table+48,201);be(table+52,400);
    be(table+56,61);be(table+60,40);be(table+64,0xbedead);
}
static unsigned reads,writes,coefficient_writes,fail_at,core_on,mem_ready;
static int rd(void *ctx,uint32_t reg,uint8_t *out,uint32_t n) {
    (void)ctx;++reads;CHECK(n && n<=CS35_HALO_TRANSFER_BYTES && !(reg&3) && !(n&3));
    if (reads+writes==fail_at) return 0;
    if (reg==0x2bc1000 && n==4) be(out,core_on);
    else if (reg==0x2900 && n==4) be(out,mem_ready);
    else {CHECK(reg>=0x2800000 && reg-0x2800000+n<=sizeof table);memcpy(out,table+(reg-0x2800000),n);}
    return 1;
}
static int wr(void *ctx,uint32_t reg,const uint8_t *data,uint32_t n) {
    (void)ctx;++writes;CHECK(data && n && n<=CS35_HALO_TRANSFER_BYTES && !(reg&3) && !(n&3));
    if (reads+writes==fail_at) return 0;
    if (reg>=0x2800000 && reg<0x2808000) ++coefficient_writes;
    else CHECK(reg>=0x3800000 && reg+n<=0x3804fec);
    return 1;
}
static void reset(void) {reads=writes=coefficient_writes=fail_at=core_on=0;mem_ready=2;table_init();}
int main(void) {
    uint8_t packet[512],params[24]={0},response[24];GprPacket p;
    le(params,0x4615);le(params+4,0x10904);le(params+8,4);le(params+16,1);
    memcpy(response,params,24);CHECK(ar_oob_parameters(params,24) && ar_oob_response(params,response,24));
    for (unsigned i=0;i<24;++i) CHECK(!ar_oob_parameters(params,i));
    le(response+12,1);CHECK(!ar_oob_response(params,response,24));memcpy(response,params,24);
    response[0]++;CHECK(!ar_oob_response(params,response,24));memcpy(response,params,24);
    response[4]++;CHECK(!ar_oob_response(params,response,24));
    for (unsigned op=0;op<2;++op) {
        uint32_t opcode=op?AR_OP_SET_CFG:AR_OP_GRAPH_OPEN;
        uint32_t n=ar_oob_command(packet,sizeof packet,0x2001,17,opcode,0x1d0004000ULL,9,2744);
        CHECK(n==40 && gpr_decode(packet,n,&p)==GprOk && p.opcode==opcode && p.dst_port==1);
        CHECK(ar_oob_word(p.payload)==0xd0004000 && ar_oob_word(p.payload+4)==1 &&
              ar_oob_word(p.payload+8)==9 && ar_oob_word(p.payload+12)==2744);
        for (unsigned cap=0;cap<40;++cap) CHECK(!ar_oob_command(packet,cap,0x2001,17,opcode,0x1d0004000ULL,9,2744));
    }
    CHECK(!ar_oob_command(NULL,512,1,1,AR_OP_SET_CFG,8,1,8));
    CHECK(!ar_oob_command(packet,512,0,1,AR_OP_SET_CFG,8,1,8));
    CHECK(!ar_oob_command(packet,512,1,0,AR_OP_SET_CFG,8,1,8));
    CHECK(!ar_oob_command(packet,512,1,1,AR_OP_SET_CFG,8,0,8));
    CHECK(!ar_oob_command(packet,512,1,1,AR_OP_GRAPH_START,8,1,8));
    CHECK(!ar_oob_command(packet,512,1,1,AR_OP_SET_CFG,UINT64_MAX-7,1,8));
    for (unsigned i=0;i<8;++i) {
        CHECK(!ar_oob_command(packet,512,1,1,AR_OP_SET_CFG,8+i,1,7));
        if (i) CHECK(!ar_oob_command(packet,512,1,1,AR_OP_SET_CFG,8+i,1,8));
    }
    ArOobLease lease={0};
    uint32_t n=ar_oob_command(packet,512,0x2001,17,AR_OP_SET_CFG,0x1d0004000ULL,9,24);
    CHECK(ar_oob_begin(&lease,packet,n) && !ar_oob_begin(&lease,packet,n));
    ArAnswer a={0};a.kind=ArBasicResult;a.opcode=GPR_OP_BASIC_RESULT;a.src_domain=GPR_DOMAIN_ADSP;
    a.dst_domain=GPR_DOMAIN_APPS;a.src_port=1;a.dst_port=0x2001;a.token=17;a.result_opcode=AR_OP_SET_CFG;
    a.payload_bytes=8;le(a.payload,AR_OP_SET_CFG);le(a.payload+4,7);
    a.token++;CHECK(!ar_oob_terminal(&lease,&a) && lease.held);a.token--;
    a.src_port++;CHECK(!ar_oob_terminal(&lease,&a));a.src_port--;
    a.status=7;CHECK(ar_oob_terminal(&lease,&a) && !lease.held); // terminal error releases ownership
    CHECK(ar_oob_begin(&lease,packet,n));lease.poisoned=1;
    CHECK(!ar_oob_terminal(&lease,&a) && !ar_oob_begin(&lease,packet,n));
    const ArFormat stereo={48000,16,2}, backend={48000,24,4};
    n=ar_config_playback_stream_ids(packet,512,0x2001,18,0x4003,0x4004,&stereo);
    CHECK(n && ar_oob_word(packet+40)==0x4003 && ar_oob_word(packet+40+ar_oob_word(packet+48)+16)==0x4004);
    CHECK(!ar_config_playback_stream_ids(packet,512,0x2001,18,0x4003,0x4003,&stereo));
    CHECK(!ar_config_playback_stream_ids(packet,512,0x2001,18,0x4003,0x4004,&backend));
    n=ar_config_playback_shmem_id(packet,512,0x2001,19,0x4001,&stereo);
    CHECK(n && gpr_decode(packet,n,&p)==GprOk && p.dst_port==0x4001 && ar_oob_word(packet+40)==0x4001);
    CHECK(!ar_config_playback_shmem_id(packet,512,0x2001,19,0x4001,&backend));
    n=ar_write_endpoint(packet,512,0x2001,20,0x4001,0x1d0000000ULL,7,1920);
    CHECK(n && gpr_decode(packet,n,&p)==GprOk && p.dst_port==0x4001 && p.opcode==AR_OP_WRITE);
    CHECK(!ar_write_endpoint(packet,512,0x2001,20,0,0x1d0000000ULL,7,1920));
    CHECK(!ar_write_endpoint(packet,512,0x2001,20,0x4001,UINT64_MAX-7,7,1920));

    Cs35Algorithms algorithms;table_init();
    CHECK(cs35_halo_algorithms(table,sizeof table,&algorithms) && algorithms.count==2);
    for (unsigned size=0;size<sizeof table;++size) CHECK(!cs35_halo_algorithms(table,size,&algorithms) && !algorithms.count);
    table_init();be(table+36,129);CHECK(!cs35_halo_algorithms(table,sizeof table,&algorithms));
    table_init();be(table+40,0x1820d6);CHECK(!cs35_halo_algorithms(table,sizeof table,&algorithms));
    table_init();be(table+52,8192);CHECK(!cs35_halo_algorithms(table,sizeof table,&algorithms));
    table_init();table[67]=0;CHECK(!cs35_halo_algorithms(table,sizeof table,&algorithms));
    table_init();CHECK(cs35_halo_algorithms(table,sizeof table,&algorithms));
    uint8_t data[300]={0};uint32_t reg;
    Cs35Coefficient c={5,12,0x5f210,0x6060300,8,data};
    CHECK(cs35_halo_coefficient_register(&algorithms,&c,&reg) && reg==0x2800000+201*4+12);
    c.kind=0x11;CHECK(cs35_halo_coefficient_register(&algorithms,&c,&reg) && reg==0x2000000+600+12);
    c.kind=5;c.version++;CHECK(cs35_halo_coefficient_register(&algorithms,&c,&reg));
    c.version+=256;CHECK(!cs35_halo_coefficient_register(&algorithms,&c,&reg));c.version=0x6060300;
    c.offset=1600;CHECK(!cs35_halo_coefficient_register(&algorithms,&c,&reg));c.offset=12;
    c.algorithm=0x5f223;CHECK(!cs35_halo_coefficient_register(&algorithms,&c,&reg));c.algorithm=0x5f210;
    Cs35Control ctl={0x5f210,5,303,4,"CAL_CHECKSUM"};
    CHECK(cs35_halo_control_register(&algorithms,&ctl,&reg) && reg==0x2800000+(201+303)*4);
    ctl.words=400;CHECK(!cs35_halo_control_register(&algorithms,&ctl,&reg));
    // Preload firmware, fetch the actual unpacked table, resolve all coefficients, then write.
    Cs35FirmwareSegment segment={0x3800000,sizeof data,data};
    ShengStockAudio stock={0};stock.available=1;stock.firmware=&segment;stock.firmware_count=1;
    stock.amps[0].coefficients=&c;stock.amps[0].count=1;Cs35HaloIo io={NULL,rd,wr,NULL};
    reset();CHECK(cs35_halo_preload(&io,&stock,0,&algorithms) && algorithms.count==2 && writes==4 && coefficient_writes==1);
    const unsigned transfers=reads+writes;
    for (unsigned fault=1;fault<=transfers;++fault) {reset();fail_at=fault;CHECK(!cs35_halo_preload(&io,&stock,0,&algorithms));}
    reset();core_on=1;CHECK(!cs35_halo_preload(&io,&stock,0,&algorithms) && !writes);
    reset();mem_ready=0;CHECK(!cs35_halo_preload(&io,&stock,0,&algorithms) && !writes);
    reset();c.algorithm=0x999;CHECK(!cs35_halo_preload(&io,&stock,0,&algorithms) && coefficient_writes==0 && !algorithms.count);
    reset();segment.reg=0x2900;CHECK(!cs35_halo_preload(&io,&stock,0,&algorithms) && !writes && !reads);
    printf("PASS stock audio/OOB/HALO: %u checks\n",checks);return 0;
}
