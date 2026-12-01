#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual restored GLINK FIFO bounds, TX wait and RX_DONE paths."""
from pathlib import Path
import os, subprocess, tempfile
root=Path(__file__).resolve().parents[4]
native=(root/'drivers/rpmsg/qcom_glink_native.c').read_text()
smem=(root/'drivers/rpmsg/qcom_glink_smem.c').read_text()
def section(s,a,b):
 i=s.index(a);return s[i:s.index(b,i)]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef uint32_t u32;
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define cpu_to_le32(x) (x)
#define le32_to_cpu(x) (x)
#define ALIGN(x,a) (((x)+(a)-1)&~((a)-1))
#define min_t(t,a,b) ((t)(a)<(t)(b)?(t)(a):(t)(b))
#define IS_ERR(x) (false)
#define PTR_ERR(x) (0L)
#define SMEM_GLINK_NATIVE_XPRT_FIFO_1 480
#define FIFO_FULL_RESERVE 8
#define TX_BLOCKED_CMD_RESERVE 8
#define rmb() ((void)0)
#define wmb() ((void)0)
#define mb() ((void)0)
#define memcpy_fromio memcpy
#define pr_err(...) ((void)0)
#define dev_err_ratelimited(...) ((void)0)
#define HZ 100
struct qcom_glink_pipe {size_t length;};
struct qcom_glink_smem {int dev;u32 remote_pid;};
struct glink_smem_pipe {struct qcom_glink_pipe native;u32 *head,*tail;void *fifo;struct qcom_glink_smem *smem;};
#define to_smem_pipe(p) ((struct glink_smem_pipe*)(p))
static void*qcom_smem_get(u32 id,u32 item,size_t*len){abort();}
struct qcom_glink {struct qcom_glink_pipe *tx_pipe;bool abort_tx,sent_read_notify,intentless;void*intent_wq;int tx_lock,tx_avail_notify,dev;};
static size_t avail;
static unsigned writes,kicks,notify;
static int wait_mode;
static struct qcom_glink *g;
static size_t qcom_glink_tx_avail(struct qcom_glink*x){return avail;}
static void qcom_glink_tx_write(struct qcom_glink*x,const void*h,size_t hl,const void*d,size_t dl){writes++;}
static void qcom_glink_tx_kick(struct qcom_glink*x){kicks++;}
static void qcom_glink_send_read_notify(struct qcom_glink*x){notify++;}
#define spin_lock_irqsave(l,f) do{(f)=0;assert(!*(l));*(l)=1;}while(0)
#define spin_unlock_irqrestore(l,f) do{(void)(f);assert(*(l));*(l)=0;}while(0)
static long mock_wait(void){if(wait_mode==1){g->abort_tx=true;return 1;}if(wait_mode==2){avail=64;return 1;}return 0;}
#define wait_event_timeout(w,cond,t) ((cond)?1:mock_wait())
struct glink_core_rx_intent {void*data;unsigned id;bool reuse;int node;};
struct glink_channel {int intent_lock,liids,done_intents,intent_work;bool intent_work_active;};
static int ack_result,ack_count,removed,queued,scheduled;
#define spin_lock(l) do{assert(!*(l));*(l)=1;}while(0)
#define spin_unlock(l) do{assert(*(l));*(l)=0;}while(0)
#define idr_remove(l,id) ((void)(removed++))
#define list_empty(l) (!*(l))
#define list_add_tail(n,l) ((void)(*(l)=1))
#define queue_work(w,l) ((void)(queued++))
#define schedule_work(w) ((void)(scheduled++))
#define kfree(p) free(p)
static int qcom_glink_send_rx_done(struct qcom_glink*x,struct glink_channel*c,struct glink_core_rx_intent*i,bool wait){assert(!wait);ack_count++;return ack_result;}
'''
sm=section(smem,'static size_t glink_smem_rx_avail(','static void glink_smem_tx_kick(')
tx=section(native,'static int qcom_glink_tx(','static int qcom_glink_send_version(')
rx=section(native,'static void qcom_glink_rx_done(struct qcom_glink *glink,','/**\n * qcom_glink_receive_version()')
tests=r'''
int main(void){
 unsigned char fifo[64]={0},out[8]={0},h[8]={1,2,3,4,5,6,7,8},d[8]={9,10,11,12,13,14,15,16};
 u32 head=8,tail=60;
 struct qcom_glink_smem s={0};
 struct glink_smem_pipe p={.native.length=64,.head=&head,.tail=&tail,.fifo=fifo,.smem=&s};
 for(unsigned i=0;i<64;i++)fifo[i]=i;
 assert(glink_smem_rx_avail(&p.native)==12);
 glink_smem_rx_peek(&p.native,out,0,8);
 assert(out[0]==60&&out[3]==63&&out[4]==0&&out[7]==3);
 glink_smem_rx_advance(&p.native,8);assert(tail==4);
 head=64;assert(!glink_smem_rx_avail(&p.native)&&!glink_smem_tx_avail(&p.native));
 head=8;tail=99;assert(!glink_smem_rx_avail(&p.native)&&!glink_smem_tx_avail(&p.native));
 memset(out,9,8);glink_smem_rx_peek(&p.native,out,0,8);for(int i=0;i<8;i++)assert(!out[i]);
 glink_smem_rx_advance(&p.native,8);assert(tail==99);
 head=60;tail=40;assert(glink_smem_tx_avail(&p.native)==28);
 glink_smem_tx_write(&p.native,h,8,d,8);
 assert(head==16&&fifo[60]==1&&fifo[63]==4&&fifo[0]==5&&fifo[3]==8&&fifo[4]==9&&fifo[11]==16);
 head=64;glink_smem_tx_write(&p.native,h,8,d,8);assert(head==64);
 struct qcom_glink_pipe q={.length=128};struct qcom_glink x={.tx_pipe=&q};g=&x;
 assert(qcom_glink_tx(g,h,128,d,0,false)==-EINVAL);
 avail=9;assert(qcom_glink_tx(g,h,8,d,1,false)==-EAGAIN&&!writes);
 avail=16;assert(!qcom_glink_tx(g,h,8,d,1,false)&&writes==1&&kicks==1);
 avail=0;wait_mode=0;assert(qcom_glink_tx(g,h,8,d,8,true)==-ETIMEDOUT&&!g->sent_read_notify&&notify==1);
 wait_mode=1;assert(qcom_glink_tx(g,h,8,d,8,true)==-ECONNRESET&&g->abort_tx);
 avail=64;assert(qcom_glink_tx(g,h,8,d,8,false)==-ECONNRESET);
 g->abort_tx=false;g->sent_read_notify=false;avail=0;wait_mode=2;
 assert(!qcom_glink_tx(g,h,8,d,8,true)&&writes==2);
 struct glink_channel c={0};struct glink_core_rx_intent i={.reuse=true};
 g->intent_wq=(void*)1;ack_result=0;qcom_glink_rx_done(g,&c,&i);assert(ack_count==1&&!queued);
 ack_result=-EAGAIN;qcom_glink_rx_done(g,&c,&i);assert(ack_count==2&&queued==1&&c.done_intents);
 qcom_glink_rx_done(g,&c,&i);assert(ack_count==2&&queued==2);
 c.done_intents=0;c.intent_work_active=true;qcom_glink_rx_done(g,&c,&i);assert(ack_count==2&&queued==3);
 g->intent_wq=NULL;c.done_intents=0;qcom_glink_rx_done(g,&c,&i);assert(scheduled==1&&ack_count==2);
 puts("PASS: actual SMEM wrap/bounds, TX alignment/reset/timeout, ADSP RX_DONE immediate/deferred and other edge behavior");
}
'''
with tempfile.TemporaryDirectory(prefix='venus-glink-') as t:
 c=Path(t)/'test.c';e=Path(t)/'test';c.write_text(pre+sm+tx+rx+tests)
 subprocess.run([os.getenv('CC','cc'),'-std=gnu11','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(c),'-o',str(e)],check=True)
 subprocess.run([str(e)],check=True)
