#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile and exercise real monitor accounting/threshold helpers."""
import pathlib, re, subprocess, tempfile, os
root=pathlib.Path(__file__).resolve().parents[4]
mm=(root/'mm/mi_memory_monitor.c').read_text()
rss=(root/'mm/rss_monitor.c').read_text()
def cut(s,a,b):
    start=s.index(a)
    return s[start:s.index(b,start)]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
typedef uint64_t u64;
#define NSEC_PER_MSEC 1000000ULL
#define PAGE_SHIFT 12
#define max(a,b) ((a)>(b)?(a):(b))
#define time_after_eq(a,b) ((long)((a)-(b)) >= 0)
'''
body=pre+cut(mm,'struct mi_mm_count {','struct mi_mm_stats {')+cut(mm,'static unsigned int mi_mm_bucket','/*\n * The donor')+cut(rss,'static u64 rss_pages_to_bytes','static void rss_send')
body+=r'''
int main(void) {
 struct mi_mm_count c={0},bg={0};
 mi_mm_add(&c, 5*NSEC_PER_MSEC, 1, true);
 mi_mm_add(&c, 20*NSEC_PER_MSEC, 7, true);
 mi_mm_add(&c, 100*NSEC_PER_MSEC, 2, true);
 mi_mm_add(&c, 101*NSEC_PER_MSEC, 0, true);
 assert(c.count==4&&c.pages==10&&c.total_ns==226*NSEC_PER_MSEC&&c.max_ns==101*NSEC_PER_MSEC);
 for(int i=0;i<4;i++) assert(c.bucket[i]==1);
 mi_mm_add(&bg, 10*NSEC_PER_MSEC, 0, false);
 mi_mm_add(&bg, 101*NSEC_PER_MSEC, 0, false);
 mi_mm_add(&bg, 301*NSEC_PER_MSEC, 0, false);
 mi_mm_add(&bg, 1001*NSEC_PER_MSEC, 0, false);
 mi_mm_add(&bg, 2001*NSEC_PER_MSEC, 0, false);
 for(int i=0;i<5;i++) assert(bg.bucket[i]==1);
 assert(rss_delta_exceeds(768,0,768)&&rss_delta_exceeds(0,768,768));
 assert(!rss_delta_exceeds(768,1,768));
 assert(rss_pages_to_bytes(768)==3145728);
 assert(rss_pages_to_bytes(1048576)==4294967296ULL);
 assert(rss_retry_due(false, 10, 100));
 assert(!rss_retry_due(true, 10, 100));
 assert(rss_retry_due(true, 100, 100));
 assert(!rss_retry_due(true, ~0UL-2, 5));
 assert(rss_retry_due(true, 5, 5));
 assert(rss_retry_due(true, 6, 5));
 puts("PASS native monitor histogram, real counts, RSS symmetric threshold, retry deadline/wrap and 64-bit byte ABI");
}
'''
with tempfile.TemporaryDirectory() as d:
    f=pathlib.Path(d)/'test.c'
    f.write_text(body)
    exe=pathlib.Path(d)/'test'
    subprocess.run([os.environ.get('CC','cc'),'-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(f),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
for k in ('XIAOMI_MI_MEMORY_MONITOR','XIAOMI_RSS_MONITOR'):
    for f in ('arch/arm64/configs/venus_bsp618_defconfig','configs/venus_6.18.65_verified.config'):
        assert 'CONFIG_'+k+'=y' in (root/f).read_text().splitlines()
assert '=== 场景: %s ===' in mm and 'KSWAPD_Avg:' in mm
assert all('nla_put' in rss and f'(skb, {i},' in rss for i in range(1,8))
print("PASS built-in config, actual ROM history keys and RSS message attributes")
