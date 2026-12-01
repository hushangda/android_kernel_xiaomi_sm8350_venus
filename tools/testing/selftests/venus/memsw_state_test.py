#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Extract real OCTVM snapshot arithmetic; drive it with bounded VM counters."""
from pathlib import Path
import os
import subprocess
import tempfile
ROOT = Path(__file__).resolve().parents[4]
s=(ROOT/"mm/mi_memsw_state.c").read_text()
fn=s[s.index("static unsigned long memsw_sub_sat("):s.index("static void memsw_sample_workfn(")]
env=r'''
#include <assert.h>
#include <stdbool.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "xiaomi_memsw_state.h"
#define PAGE_SHIFT 12
#define READ_ONCE(x) (x)
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define NR_FREE_PAGES 0
#define NR_FILE_PAGES 1
static unsigned long free_pages,file_pages,cache_pages,totalreserve_pages;
static long swap_pages,total_swap_pages;
static unsigned long memsw_mem_threshold,memsw_swap_threshold;
static unsigned long global_zone_page_state(int i){assert(i==NR_FREE_PAGES);return free_pages;}
static unsigned long global_node_page_state(int i){assert(i==NR_FILE_PAGES);return file_pages;}
static unsigned long total_swapcache_pages(void){return cache_pages;}
static long get_nr_swap_pages(void){return swap_pages;}
'''
tests=r'''
int main(void){
 struct xiaomi_memsw_state_data e;
 assert(sizeof(e)==40&&offsetof(struct xiaomi_memsw_state_data,mem_threshold)==8);
 assert(XIAOMI_MEMSW_GET_MEM==0xae11&&XIAOMI_MEMSW_SET_SWAP==0xae14);
 free_pages=1024;totalreserve_pages=256;file_pages=2048;cache_pages=512;
 swap_pages=2048;total_swap_pages=8192;
 memset(&e,0xff,sizeof(e));assert(!memsw_snapshot(&e));
 assert(e.current_freeram==9216&&e.current_freeswap==8192);
 for(size_t i=2;i<8;i++)assert(!((unsigned char*)&e)[i]);
 memsw_mem_threshold=9215;memsw_swap_threshold=8191;assert(!memsw_snapshot(&e));
 memsw_mem_threshold=9216;assert(memsw_snapshot(&e)&&e.low_mem_triggered&&!e.low_swap_triggered);
 memsw_swap_threshold=8192;assert(memsw_snapshot(&e)&&e.low_mem_triggered&&e.low_swap_triggered);
 memsw_mem_threshold=0;assert(memsw_snapshot(&e)&&!e.low_mem_triggered&&e.low_swap_triggered);
 total_swap_pages=0;assert(!memsw_snapshot(&e)&&!e.low_swap_triggered);
 free_pages=0;file_pages=0;swap_pages=-1;
 assert(!memsw_snapshot(&e)&&!e.current_freeram&&!e.current_freeswap);
 free_pages=ULONG_MAX;totalreserve_pages=0;file_pages=ULONG_MAX;cache_pages=0;
 assert(memsw_free_kb()==ULONG_MAX);
 puts("PASS: OCTVM native ABI, KiB counters, disabled thresholds, equality, swap absence, saturation and zeroed padding");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="venus-memsw-") as t:
    p=Path(t)/"test.c";p.write_text(env+fn+tests);exe=Path(t)/"test"
    (Path(t)/"xiaomi_memsw_state.h").write_bytes((ROOT/"include/uapi/linux/xiaomi_memsw_state.h").read_bytes())
    subprocess.run([os.environ.get("CC","cc"),"-std=gnu11","-O2","-Wall","-Wextra","-Werror",str(p),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
