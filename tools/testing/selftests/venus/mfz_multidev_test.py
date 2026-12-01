#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual multi-device group I/O dispatcher with mock backends."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[4]
s = (ROOT / "drivers/block/zram/zram_group_io.c").read_text()
fn = s[s.index("int mi_zram_group_io("):s.index("EXPORT_SYMBOL_GPL(mi_zram_group_io);")]
env = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t u32;
#define PAGE 4096ULL
struct mem_cgroup { int unused; };
struct zram {
 int init_lock, pp_in_progress;
 bool initialized, group_enabled, backing_dev, bdev;
 u64 available, scanned, moved;
 int fail_scan, fail_io;
};
struct zram_pp_ctl { u64 selected; };
struct zram_wb_ctl { u64 processed_bytes; };
static int zram_index_mutex, zram_index_idr;
static struct zram devices[4];
static int calls, active;
static struct zram_pp_ctl pp;
static struct zram_wb_ctl wb;
static bool fail_alloc, cancel_now;
#define idr_for_each_entry(p,z,i) for ((void)(p),i=0;i<4 && ((z)=&devices[i]);i++)
static void mutex_lock(int *l){assert(!*l);*l=1;}
static void mutex_unlock(int*l){assert(*l);*l=0;}
static void down_read(int*l){assert(!*l);*l=1;}
static void up_read(int*l){assert(*l);*l=0;}
static int atomic_xchg(int*p,int n){int v=*p;*p=n;return v;}
static void atomic_set(int*p,int n){*p=n;}
static bool init_done(struct zram*z){return z->initialized;}
static struct zram_pp_ctl *init_pp_ctl(void){if(fail_alloc)return NULL;assert(!active);active=1;pp.selected=0;return &pp;}
static struct zram_wb_ctl *init_wb_ctl(struct zram*z){assert(z->init_lock);wb.processed_bytes=0;return &wb;}
static void release_pp_ctl(struct zram*z,struct zram_pp_ctl*p){assert(z->init_lock);if(p){assert(active&&p==&pp);active=0;}}
static void release_wb_ctl(struct zram_wb_ctl*w){assert(!w||w==&wb);}
static bool cancel(void*c){(void)c;return cancel_now;}
static int zram_group_scan_slots(struct zram*z,struct mem_cgroup*m,u64 n,bool write,u32 ratio,
 struct zram_pp_ctl*p,bool(*cancelled)(void*),void*ctx){
 (void)m;(void)write;(void)ratio;(void)cancelled;(void)ctx;
 assert(z->init_lock&&z->pp_in_progress&&n>0);calls++;z->scanned=n;
 if(z->fail_scan)return z->fail_scan;
 u64 limit=(n/PAGE+(n%PAGE!=0))*PAGE;
 p->selected=z->available<limit?z->available:limit;return 0;
}
static int transfer(struct zram*z,struct zram_pp_ctl*p,u64*out){
 assert(z->init_lock&&z->pp_in_progress);*out=p->selected;z->moved+=*out;
 return z->fail_io;
}
static int zram_prefetch_slots(struct zram*z,struct zram_pp_ctl*p,u64*out,
 bool(*c)(void*),void*ctx){(void)c;(void)ctx;return transfer(z,p,out);}
static int zram_writeback_slots(struct zram*z,struct zram_pp_ctl*p,struct zram_wb_ctl*w,
 bool(*c)(void*),void*ctx){(void)c;(void)ctx;return transfer(z,p,&w->processed_bytes);}
'''
tests = r'''
static struct mem_cgroup group;
static void reset(void){
 assert(!zram_index_mutex&&!active);
 memset(devices,0,sizeof(devices));calls=0;fail_alloc=cancel_now=false;
}
static void enable(int i,u64 pages){devices[i].initialized=devices[i].group_enabled=
 devices[i].backing_dev=devices[i].bdev=true;devices[i].available=pages*PAGE;}
static void unlocked(void){assert(!zram_index_mutex&&!active);for(int i=0;i<4;i++)assert(!devices[i].init_lock);}
int main(void){
 u64 done;
 for(int write=0;write<=1;write++){
  reset();enable(0,0);enable(1,3);enable(2,10);
  assert(!mi_zram_group_io(&group,5*PAGE,write,&done,100,NULL,NULL));
  assert(done==5*PAGE&&devices[0].moved==0&&devices[1].moved==3*PAGE&&devices[2].moved==2*PAGE);
  assert(devices[2].scanned==2*PAGE&&calls==3);unlocked();
  reset();enable(0,2);enable(1,3);
  assert(!mi_zram_group_io(&group,2*PAGE+1,write,&done,100,NULL,NULL));
  assert(done==3*PAGE&&devices[1].scanned==1);unlocked();
  reset();enable(0,2);enable(1,3);devices[0].pp_in_progress=1;
  assert(!mi_zram_group_io(&group,3*PAGE,write,&done,100,NULL,NULL));
  assert(done==3*PAGE&&devices[0].pp_in_progress==1);unlocked();
  reset();enable(0,2);enable(1,1);devices[0].pp_in_progress=1;
  assert(mi_zram_group_io(&group,3*PAGE,write,&done,100,NULL,NULL)==-EAGAIN);
  assert(done==PAGE&&devices[0].pp_in_progress==1);unlocked();
  reset();enable(0,1);enable(1,2);devices[1].fail_io=-EIO;
  assert(mi_zram_group_io(&group,4*PAGE,write,&done,100,NULL,NULL)==-EIO);
  assert(done==3*PAGE&&!devices[0].pp_in_progress&&!devices[1].pp_in_progress);unlocked();
 }
 reset();assert(mi_zram_group_io(&group,PAGE,false,&done,100,NULL,NULL)==-ENODEV&&!done);unlocked();
 reset();enable(0,1);fail_alloc=true;assert(mi_zram_group_io(&group,PAGE,false,&done,100,NULL,NULL)==-ENOMEM&&!done&&!devices[0].pp_in_progress);unlocked();
 reset();enable(0,1);cancel_now=true;assert(mi_zram_group_io(&group,PAGE,false,&done,100,cancel,NULL)==-EINTR&&!done);unlocked();
 puts("PASS: real group dispatcher, sparse first device, aggregate byte budget, page rounding, busy device, partial IO errors and cancellation");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="venus-mfz-multidev-") as t:
    p=Path(t)/"test.c"
    p.write_text(env+fn+tests)
    exe=Path(t)/"test"
    subprocess.run([os.environ.get("CC","cc"),"-std=gnu11","-O2","-Wall","-Wextra","-Werror",str(p),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
