#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise actual MIMD admission, per-request worker and shutdown functions.

Only VM reclaim, user access and the kernel workqueue environment are doubles.
This does not validate the real freezer, proc rundown or hardware reclaim.
"""
from pathlib import Path
import importlib.util
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('extract', HERE / 'mi_memcg_test.py')
a = importlib.util.module_from_spec(spec)
spec.loader.exec_module(a)
s = (a.ROOT / 'drivers/misc/perf_helper_reclaim.c').read_text()
helper = (a.ROOT / 'drivers/misc/perf_helper.c').read_text()
state = s[s.index('#define MIMD_RECLAIM_QUEUE'):s.index('static bool mimd_reclaim_available')]
env = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/types.h>
#define __user
#define __init
#define BUFF_SIZE 64
#define PAGE_SHIFT 12
#define DEFINE_SPINLOCK(n) pthread_mutex_t n=PTHREAD_MUTEX_INITIALIZER
#define spin_lock(p) assert(!pthread_mutex_lock(p))
#define spin_unlock(p) assert(!pthread_mutex_unlock(p))
#define READ_ONCE(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)
#define WRITE_ONCE(v,n) __atomic_store_n(&(v), (n), __ATOMIC_RELAXED)
#define min(a,b) ((a)<(b)?(a):(b))
#define time_before(a,b) ((long)((a)-(b))<0)
#define msecs_to_jiffies(n) (n)
#define WQ_UNBOUND 1
#define WQ_FREEZABLE 2
#define WQ_MEM_RECLAIM 4
struct file {};
struct work_struct {int unused;};
struct workqueue_struct {bool live;};
static struct work_struct mimd_reclaim_work;
static struct workqueue_struct test_wq;
static unsigned long jiffies;
static atomic_bool queued;
static bool allocation_fail, copy_fail, memcg_disabled, memcg_online=true;
static unsigned allocation_calls, destroy_calls;
static bool queue_work(struct workqueue_struct*w,struct work_struct*work)
{
 assert(w==&test_wq && w->live && work==&mimd_reclaim_work);
 return !atomic_exchange(&queued,true);
}
static struct workqueue_struct *alloc_workqueue(const char *name,unsigned flags,int max)
{
 assert(!strcmp(name,"mimd_reclaim") && flags==7 && max==1);
 allocation_calls++;
 if(allocation_fail)return NULL;
 assert(!test_wq.live);test_wq.live=true;return &test_wq;
}
static void destroy_workqueue(struct workqueue_struct*);
enum {XIAOMI_RECLAIM_ANON=1,XIAOMI_RECLAIM_FILE=3};
static int root_object,*root_mem_cgroup=&root_object;
static bool mem_cgroup_disabled(void) {return memcg_disabled;}
static bool mem_cgroup_online(int*m) {assert(m==root_mem_cgroup);return memcg_online;}
static unsigned calls,anon_calls,file_calls,mode,advance,stop_after;
static unsigned long results[64],result_count;
static unsigned long xiaomi_reclaim_memcg(int*,unsigned long,int);
static void cond_resched(void) {jiffies+=advance;}
static void global_reclaim_record(unsigned long n)
{
 assert(result_count<64);results[result_count++]=n;
}
static int copy_from_user(void*d,const void*s,size_t n)
{
 if(copy_fail)return 1;memcpy(d,s,n);return 0;
}
static int kstrtoul(const char *s,unsigned base,unsigned long *out)
{
 char *end;unsigned long n;
 if(*s=='+')s++;
 if(*s<'0'||*s>'9')return -EINVAL;
 errno=0;n=strtoul(s,&end,base);
 if(errno==ERANGE)return -ERANGE;
 if(*end=='\n')end++;
 if(*end)return -EINVAL;
 *out=n;return 0;
}
"""
functions = ''.join(a.function(s, n) for n in [
    'mimd_reclaim_available', 'mimd_reclaim_decode', 'mimd_reclaim_run',
    'mimd_reclaim_worker', 'mimd_reclaim_submit', 'mimd_reclaim_init',
    'mimd_reclaim_exit'])
functions += a.function(helper, 'global_reclaim_write')
tests = r"""
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed=PTHREAD_COND_INITIALIZER;
static bool block_backend, backend_entered, release_backend, destroy_entered;
static bool worker_started;
static pthread_t worker_thread;

static unsigned long xiaomi_reclaim_memcg(int*m,unsigned long n,int type)
{
 assert(m==root_mem_cgroup && n && n<=1024);calls++;
 if(type==XIAOMI_RECLAIM_ANON)anon_calls++;
 else {assert(type==XIAOMI_RECLAIM_FILE);file_calls++;}
 if(calls==stop_after)WRITE_ONCE(mimd_reclaim_stopping,true);
 assert(!pthread_mutex_lock(&gate));
 if(block_backend) {
  backend_entered=true;assert(!pthread_cond_broadcast(&gate_changed));
  while(!release_backend)assert(!pthread_cond_wait(&gate_changed,&gate));
 }
 assert(!pthread_mutex_unlock(&gate));
 if(mode==1 || (mode==2 && type==XIAOMI_RECLAIM_ANON))return 0;
 return n;
}
static void process_one(void)
{
 assert(atomic_exchange(&queued,false));
 mimd_reclaim_worker(&mimd_reclaim_work);
}
static void destroy_workqueue(struct workqueue_struct*w)
{
 assert(w==&test_wq && w->live && !mimd_reclaim_wq);
 assert(READ_ONCE(mimd_reclaim_stopping));
 /* Blocking destruction must not hold the admission lock. */
 assert(!pthread_mutex_trylock(&mimd_reclaim_lock));
 assert(!pthread_mutex_unlock(&mimd_reclaim_lock));
 assert(mimd_reclaim_submit(1)==-ESHUTDOWN);
 destroy_calls++;
 assert(!pthread_mutex_lock(&gate));
 destroy_entered=true;assert(!pthread_cond_broadcast(&gate_changed));
 assert(!pthread_mutex_unlock(&gate));
 if(worker_started) {
  assert(!pthread_join(worker_thread,NULL));worker_started=false;
 }
 while(atomic_load(&queued))process_one();
 w->live=false;
}
static void reset_run(void)
{
 calls=anon_calls=file_calls=mode=advance=stop_after=0;
 WRITE_ONCE(mimd_reclaim_stopping,false);jiffies=0;
}
static void *run_worker(void *unused)
{
 process_one();return NULL;
}
static void *run_exit(void *unused)
{
 mimd_reclaim_exit();return NULL;
}
int main(void)
{
 struct mimd_reclaim_request r;
 assert(!mimd_reclaim_decode(30012500,&r)&&r.type==3&&r.pages==12500);
 assert(!mimd_reclaim_decode(20001250,&r)&&r.type==2&&r.pages==1250);
 assert(!mimd_reclaim_decode(262144,&r)&&!r.type&&r.pages==262144);
 assert(mimd_reclaim_decode(10000001,&r)==-EINVAL);
 assert(mimd_reclaim_decode(~0UL,&r)==-EINVAL);
 for(unsigned type=0;type<4;type++)if(type!=1) {
  reset_run();r=(struct mimd_reclaim_request){.pages=2500,.type=type};
  assert(mimd_reclaim_run(&r)==2500&&calls==3);
  assert(type==0?(anon_calls==2&&file_calls==1):type==2?!file_calls:!anon_calls);
  reset_run();mode=1;
  assert(!mimd_reclaim_run(&r)&&calls==(type?1:2));
  reset_run();stop_after=1;
  assert(mimd_reclaim_run(&r)==1024&&calls==1);
  reset_run();advance=5000;
  assert(mimd_reclaim_run(&r)==1024&&calls==1);
 }
 reset_run();r=(struct mimd_reclaim_request){.pages=2500};mode=2;
 assert(mimd_reclaim_run(&r)==2500&&file_calls==3&&anon_calls==3);
 reset_run();r.pages=9999999;
 assert(mimd_reclaim_run(&r)==4096UL*1024&&calls==4096);
 reset_run();memcg_disabled=true;
 assert(!mimd_reclaim_run(&r)&&!calls);
 assert(mimd_reclaim_submit(1)==-ENODEV);
 memcg_disabled=false;memcg_online=false;
 assert(mimd_reclaim_submit(1)==-ENODEV);
 memcg_online=true;root_mem_cgroup=NULL;
 assert(mimd_reclaim_submit(1)==-ENODEV);
 root_mem_cgroup=&root_object;
 assert(mimd_reclaim_submit(1)==-ESHUTDOWN);

 allocation_fail=true;
 assert(mimd_reclaim_init()==-ENOMEM && !mimd_reclaim_wq);
 mimd_reclaim_exit();assert(!destroy_calls);
 allocation_fail=false;assert(!mimd_reclaim_init());
 for(unsigned i=0;i<16;i++)assert(!mimd_reclaim_submit(30000001+i));
 assert(mimd_reclaim_submit(20000001)==-ENOSPC);
 assert(!mimd_reclaim_submit(0) && mimd_reclaim_count==16);
 process_one();
 /* One callback leaves the rest queued for a later, freezeable dispatch. */
 assert(result_count==1 && results[0]==1 && mimd_reclaim_count==15);
 assert(atomic_load(&queued));
 for(unsigned i=1;i<16;i++) {
  process_one();assert(result_count==i+1 && results[i]==i+1);
 }
 assert(!mimd_reclaim_count && !atomic_load(&queued));
 assert(global_reclaim_write(NULL,"",0,NULL)==-EINVAL);
 assert(global_reclaim_write(NULL,"0",1,NULL)==1);
 assert(!mimd_reclaim_count && !atomic_load(&queued));
 assert(global_reclaim_write(NULL,"30000003\n",9,NULL)==9);
 process_one();assert(results[result_count-1]==3);
 const char *bad[]={"-1"," 1","1x","1\n2","10000001","40000000"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++)
  assert(global_reclaim_write(NULL,bad[i],strlen(bad[i]),NULL)==-EINVAL);
 assert(global_reclaim_write(NULL,"1\0junk",6,NULL)==-EINVAL);
 char huge[64];memset(huge,'1',sizeof(huge));
 assert(global_reclaim_write(NULL,huge,sizeof(huge),NULL)==-EINVAL);
 copy_fail=true;
 assert(global_reclaim_write(NULL,"1",1,NULL)==-EFAULT);
 copy_fail=false;memcg_disabled=true;
 assert(global_reclaim_write(NULL,"1",1,NULL)==-ENODEV);
 assert(global_reclaim_write(NULL,"0",1,NULL)==-ENODEV);
 memcg_disabled=false;
 assert(!mimd_reclaim_count && !atomic_load(&queued));

 /* Pending jobs are cancelled without a stale queue pointer or VM calls. */
 assert(!mimd_reclaim_submit(20000001));
 unsigned before=calls;unsigned long completed=result_count;
 mimd_reclaim_exit();
 assert(!mimd_reclaim_wq && !mimd_reclaim_count && !atomic_load(&queued));
 assert(calls==before && result_count==completed && destroy_calls==1);
 assert(global_reclaim_write(NULL,"1",1,NULL)==-ESHUTDOWN);
 assert(global_reclaim_write(NULL,"0",1,NULL)==-ESHUTDOWN);
 mimd_reclaim_exit();assert(destroy_calls==1);

 /* Stop while an actual worker body is inside its first bounded VM call. */
 assert(!mimd_reclaim_init());reset_run();
 block_backend=true;backend_entered=release_backend=destroy_entered=false;
 assert(!mimd_reclaim_submit(20002500));
 assert(!mimd_reclaim_submit(30000001));
 worker_started=true;
 assert(!pthread_create(&worker_thread,NULL,run_worker,NULL));
 assert(!pthread_mutex_lock(&gate));
 while(!backend_entered)assert(!pthread_cond_wait(&gate_changed,&gate));
 assert(!pthread_mutex_unlock(&gate));
 pthread_t stopper;assert(!pthread_create(&stopper,NULL,run_exit,NULL));
 assert(!pthread_mutex_lock(&gate));
 while(!destroy_entered)assert(!pthread_cond_wait(&gate_changed,&gate));
 assert(!pthread_mutex_unlock(&gate));
 assert(mimd_reclaim_submit(1)==-ESHUTDOWN);
 assert(!pthread_mutex_lock(&gate));
 release_backend=true;assert(!pthread_cond_broadcast(&gate_changed));
 assert(!pthread_mutex_unlock(&gate));
 assert(!pthread_join(stopper,NULL));
 assert(calls==1 && results[result_count-1]==1024);
 assert(!mimd_reclaim_wq && !mimd_reclaim_count && !atomic_load(&queued));
 assert(destroy_calls==2 && !test_wq.live);
 puts("PASS: actual global parser/admission, one-request work dispatch, FIFO/backpressure, unavailable memcg, zero requests, VM bounds, pending and in-flight shutdown");
}
"""
with tempfile.TemporaryDirectory(prefix='mimd-reclaim-') as d:
    p = Path(d)
    (p / 'test.c').write_text(env + state + functions + tests)
    subprocess.run([os.environ.get('HOSTCC', 'clang'), '-std=gnu11', '-O1', '-g',
        '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror',
        '-fsanitize=address,undefined', '-no-pie', '-pthread',
        str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
