#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the actual AVCS request/response code with a mocked APR transport."""
from pathlib import Path
import os,subprocess,tempfile
root=Path(__file__).resolve().parents[4]
s=(root/'techpack/audio/dsp/q6core.c').read_text()
h=(root/'techpack/audio/include/dsp/q6core.h').read_text()
a=(root/'techpack/audio/include/ipc/apr.h').read_text()
def segment(src,start,end):
 i=src.index(start);return src[i:src.index(end,i)]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
typedef uint32_t u32;typedef uint8_t u8;
#define __packed __attribute__((packed))
#define APR_MAX_BUF 512
#define APR_BASIC_RSP_RESULT 0x110e8
#define AVCS_LOAD_MODULES 1
#define AVCS_UNLOAD_MODULES 0
#define AVCS_CMD_LOAD_MODULES 0x12989
#define AVCS_CMD_UNLOAD_MODULES 0x1298a
#define AVCS_CMD_RSP_LOAD_MODULES 0x1298b
#define MDF_MAP_TOKEN 0xf000
#define ADSP_MODULES_READY_AVS_STATE 5
#define ADSP_STATE_READY_TIMEOUT_MS 3000
#define TIMEOUT_MS 1000
#define APR_MSG_TYPE_SEQ_CMD 0
#define APR_HDR_SIZE 20
#define APR_PKT_VER 0
#define APR_HDR_LEN(n) ((n)/4)
#define APR_HDR_FIELD(a,b,c) ((a)+(b)+(c))
#define GFP_KERNEL 0
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define pr_debug(...) ((void)0)
#define pr_err(...) ((void)0)
#define pr_err_ratelimited(...) ((void)0)
#define pr_warn_ratelimited(...) ((void)0)
#define pr_info_ratelimited(...) ((void)0)
#define DEFINE_SPINLOCK(x) int x
#define spin_lock_irqsave(l,f) do { (f)=0; assert(!*(l)); *(l)=1; } while(0)
#define spin_unlock_irqrestore(l,f) do { (void)(f); assert(*(l)); *(l)=0; } while(0)
#define mutex_lock(l) do{assert(!*(l));*(l)=1;}while(0)
#define mutex_unlock(l) do{assert(*(l));*(l)=0;}while(0)
#define kzalloc(n,f) calloc(1,(n))
#define kfree(p) free(p)
static unsigned long jiffies;
#define msecs_to_jiffies(n) (n)
#define time_after(a,b) ((a)>(b))
#define msleep(n) (jiffies+=(n))
struct completion {int done;};
static void init_completion(struct completion*c){c->done=0;}
static void complete(struct completion*c){assert(!c->done);c->done=1;}
static unsigned long wait_for_completion_timeout(struct completion*c,unsigned long t){return c->done?1:0;}
static struct {int cmd_lock,avs_state,param;void*core_handle_q;} q6core_lcl={0,5,5,(void*)1};
static void q6core_is_adsp_ready(void){q6core_lcl.param=5;}
static void ocm_core_open(void){}
'''
abi=segment(a,'struct apr_hdr {','};')+'};\n'+segment(a,'struct apr_client_data {','typedef int32_t (*apr_fn)')+segment(h,'struct avcs_load_unload_modules_sec_payload {','int32_t q6core_avcs_load_unload_modules(')
helper=segment(s,'struct q6core_module_request {','struct generic_get_data_ {')
transport=r'''
enum {GOOD,SHORT,LONG,BAD_COUNT,STALE_THEN_GOOD,ACK_ONLY,DSP_FAIL,RESET,UNLOAD_OK,SEND_FAIL};
static int mode,send_count;static u32 last_token;
static int apr_send_pkt(void *handle,u32 *buf)
{
 struct avcs_cmd_dynamic_modules *m=(void*)buf;
 struct q6core_module_request *req=q6core_module_pending;
 unsigned char payload[256]={0};
 struct apr_client_data d={.opcode=AVCS_CMD_RSP_LOAD_MODULES,.payload=payload,.token=m->hdr.token,.payload_size=m->meminfo.buffer_size};
 assert(handle&&req&&req->token==m->hdr.token&&req->token!=0&&req->token!=last_token);
 last_token=req->token;send_count++;
 assert(m->hdr.pkt_size==sizeof(*m)+m->meminfo.buffer_size-sizeof(m->payload));
 assert(d.payload_size==req->response_size);
 if(mode==SEND_FAIL)return -EIO;
 if(mode==RESET){q6core_module_reset();return m->hdr.pkt_size;}
 if(mode==UNLOAD_OK){d.opcode=APR_BASIC_RSP_RESULT;q6core_module_response(&d,m->hdr.opcode,0);return m->hdr.pkt_size;}
 if(mode==DSP_FAIL){d.opcode=APR_BASIC_RSP_RESULT;q6core_module_response(&d,m->hdr.opcode,2);return m->hdr.pkt_size;}
 memcpy(payload,(unsigned char*)m+sizeof(struct apr_hdr)+sizeof(struct avcs_load_unload_modules_meminfo),d.payload_size);
 ((struct avcs_load_unload_modules_payload*)payload)->load_unload_info[0].handle_lsw=0x1234;
 if(mode==SHORT)d.payload_size--;
 if(mode==LONG)d.payload_size++;
 if(mode==BAD_COUNT)((struct avcs_load_unload_modules_payload*)payload)->num_modules++;
 if(mode==STALE_THEN_GOOD){d.token--;q6core_module_response(&d,AVCS_CMD_LOAD_MODULES,0);assert(!req->done);d.token++;}
 if(mode==GOOD||mode==ACK_ONLY){
  d.opcode=APR_BASIC_RSP_RESULT;q6core_module_response(&d,AVCS_CMD_LOAD_MODULES,0);
  assert(!req->done);
  if(mode==ACK_ONLY)return m->hdr.pkt_size;
  d.opcode=AVCS_CMD_RSP_LOAD_MODULES;
 }
 q6core_module_response(&d,AVCS_CMD_LOAD_MODULES,0);
 assert(req->done);
 /* Duplicate response cannot complete the transaction twice. */
 q6core_module_response(&d,AVCS_CMD_LOAD_MODULES,0);
 return m->hdr.pkt_size;
}
'''
fn=segment(s,'int32_t q6core_avcs_load_unload_modules(','EXPORT_SYMBOL(q6core_avcs_load_unload_modules);')
test=r'''
int main(void)
{
 size_t bytes=sizeof(struct avcs_load_unload_modules_payload)+2*sizeof(struct avcs_load_unload_modules_sec_payload);
 struct avcs_load_unload_modules_payload *p=calloc(1,bytes);assert(p);
 p->num_modules=2;
 assert(q6core_avcs_load_unload_modules(NULL,1)==-EINVAL);
 assert(q6core_avcs_load_unload_modules(p,5)==-EINVAL);
 p->num_modules=0;assert(q6core_avcs_load_unload_modules(p,1)==-EINVAL);
 p->num_modules=UINT32_MAX;assert(q6core_avcs_load_unload_modules(p,1)==-EINVAL);
 p->num_modules=2;assert(!send_count);
 mode=GOOD;assert(!q6core_avcs_load_unload_modules(p,1));assert(p->load_unload_info[0].handle_lsw==0x1234&&!q6core_module_pending);
 for(int i=SHORT;i<=BAD_COUNT;i++){mode=i;p->load_unload_info[0].handle_lsw=0;assert(q6core_avcs_load_unload_modules(p,1)==-EPROTO);assert(!p->load_unload_info[0].handle_lsw&&p->num_modules==2&&!q6core_module_pending);}
 mode=STALE_THEN_GOOD;assert(!q6core_avcs_load_unload_modules(p,1));
 mode=ACK_ONLY;assert(q6core_avcs_load_unload_modules(p,1)==-ETIMEDOUT&&!q6core_module_pending);
 struct apr_client_data late={.opcode=AVCS_CMD_RSP_LOAD_MODULES,.token=last_token,.payload=p,.payload_size=bytes};
 q6core_module_response(&late,AVCS_CMD_LOAD_MODULES,0);
 mode=DSP_FAIL;assert(q6core_avcs_load_unload_modules(p,1)==-EIO&&!q6core_module_pending);
 mode=RESET;assert(q6core_avcs_load_unload_modules(p,1)==-ENETRESET&&!q6core_module_pending);
 mode=UNLOAD_OK;assert(!q6core_avcs_load_unload_modules(p,0));
 mode=SEND_FAIL;assert(q6core_avcs_load_unload_modules(p,1)==-EIO&&!q6core_module_pending);
 free(p);
 puts("PASS: actual AVCS load/unload, basic ACK, oversized/short/count mismatch, stale/duplicate/late response, timeout, reset, DSP error, send failure and packet bounds");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='venus-avcs-') as t:
 c=Path(t)/'test.c';exe=Path(t)/'test';c.write_text(pre+abi+helper+transport+fn+test)
 subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-address-of-packed-member','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(c),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
