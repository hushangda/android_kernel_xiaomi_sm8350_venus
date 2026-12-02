#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the real allocation DFX accounting and notification state helpers."""
from pathlib import Path
import os
import subprocess
import tempfile
root = Path(__file__).resolve().parents[4]
mf = (root / "mm/mi_mem_fault_events.c").read_text()
llm = (root / "mm/mi_low_lat_mem_dfx.c").read_text()
def cut(s,a,b):
    i=s.index(a)
    return s[i:s.index(b,i)]
pre=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <assert.h>
#include <errno.h>
typedef uint64_t u64;
typedef uint32_t u32;
#define NSEC_PER_MSEC 1000000ULL
#define LLM_BUCKETS 12
#define min_t(t,a,b) ((t)(a)<(t)(b)?(t)(a):(t)(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define div_u64(a,b) ((a)/(b))
#define ilog2(a) (63-__builtin_clzll(a))
#define WRITE_ONCE(x,v) ((x)=(v))
#define time_before(a,b) ((long)((a)-(b))<0)
#define MI_MEM_ALLOC_FAULT_CODE 902006701
struct mi_mem_fault_sample {u64 elapsed_ns,pages;u32 kind,scene,tgid;};
'''
code=pre+cut(mf,'enum mi_fault_state {','static DEFINE_SPINLOCK')+r'''
static enum mi_fault_state mf_state;
static unsigned long mf_deadline;
static struct mi_mem_fault_sample mf_sample,mf_last;
static int mf_last_result;
static u64 mf_timeout,mf_acked;
'''+cut(mf,'static bool mf_expire_locked(','static void mf_timeout_work')+cut(mf,'static int mf_ack_locked(','static ssize_t mem_event_notify_store')+cut(llm,'struct llm_count {','static DEFINE_SPINLOCK')+cut(llm,'static unsigned int llm_bucket(','static void llm_begin')
code+=r'''
int main(void){
 mf_sample.elapsed_ns=123000000;
 mf_sample.tgid=42;
 mf_state=MF_QUEUED;mf_deadline=100;
 assert(!mf_expire_locked(99));assert(mf_ack_locked(902006701,0,99)==-ENOENT);
 assert(mf_expire_locked(100)&&mf_state==MF_IDLE&&mf_timeout==1);
 mf_state=MF_WAIT_ACK;mf_deadline=200;
 assert(mf_ack_locked(123,0,199)==-EINVAL&&mf_state==MF_WAIT_ACK);
 assert(!mf_ack_locked(902006701,-EIO,199)&&mf_state==MF_IDLE);
 assert(mf_acked==1&&mf_last_result==-EIO&&mf_last.tgid==42);
 assert(mf_ack_locked(902006701,0,199)==-ENOENT);
 mf_state=MF_WAIT_ACK;mf_deadline=300;
 assert(mf_expire_locked(300)&&mf_state==MF_EXPIRED);
 assert(mf_ack_locked(902006701,0,301)==-ESTALE&&mf_state==MF_IDLE);
 assert(mf_acked==1&&mf_timeout==2&&mf_last_result==-ETIMEDOUT);
 mf_state=MF_QUEUED;mf_deadline=5;
 assert(!mf_expire_locked(~0UL-1));assert(mf_expire_locked(5));
 unsigned int scene=0;
 for(unsigned int s=101;s<=105;s++){
  assert(!llm_scene_command(&scene,s)&&scene==s);
  assert(!llm_scene_command(&scene,s));
  assert(llm_scene_command(&scene,s==105?101:s+1)==-EBUSY);
  assert(!llm_scene_command(&scene,s+100)&&scene==0);
 }
 assert(llm_scene_command(&scene,106)==-EINVAL);
 assert(llm_scene_command(&scene,201)==0);
 struct llm_count c={0};
 for(unsigned i=0;i<LLM_BUCKETS;i++){
  u64 ns=i?((u64)1<<(i-1))*NSEC_PER_MSEC:500000;
  assert(llm_bucket(ns)==i);llm_count_add(&c,ns,i>=10);
 }
 for(unsigned i=0;i<LLM_BUCKETS;i++)assert(c.bins[i]==1);
 assert(c.count==12&&c.timeouts==2&&c.max_ns==1024*NSEC_PER_MSEC);
 assert(llm_bucket(100000*NSEC_PER_MSEC)==11);
 puts("PASS native DFX histograms and scene commands; fault ACK, stale ACK, timeout, wrap and error propagation");
}
'''
with tempfile.TemporaryDirectory(prefix="venus-dfx-") as d:
    c=Path(d)/"test.c";exe=Path(d)/"test"
    c.write_text(code)
    subprocess.run([os.getenv("CC","cc"),"-std=gnu11","-Wall","-Wextra","-Werror","-fsanitize=address,undefined","-fno-sanitize-recover=all","-no-pie",str(c),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
for key in ("XIAOMI_MEM_FAULT_EVENTS","XIAOMI_LOW_LAT_MEM_DFX"):
    for f in ("arch/arm64/configs/venus_bsp618_defconfig","configs/venus_6.18.65_verified.config"):
        assert f"CONFIG_{key}=y" in (root/f).read_text().splitlines()
print("PASS both built-in configurations")
