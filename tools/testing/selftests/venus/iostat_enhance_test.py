#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile the actual F2FS enhanced I/O accounting helpers on the host."""
import os
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[4]
src = (root / "fs/f2fs/mi_iostat_enhance.c").read_text()

def cut(a, b):
    start = src.index(a)
    return src[start:src.index(b, start)]

body = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t u32;
#define U64_MAX UINT64_MAX
#define U32_MAX UINT32_MAX
#define NSEC_PER_SEC 1000000000ULL
#define SZ_1K 1024U
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define WRITE_ONCE(a,b) ((a)=(b))
'''
body += cut("#define MI_PRIOS", "struct mi_snapshot")
body += cut("static u32 mi_generation", "static const char * const mi_prio_names")
body += cut("static void mi_clear_locked", "/* The donor monitors")
body += cut("static void mi_add", "void mi_iostat_enhance_complete")
body += cut("static void mi_range_name", "static int mi_hist_show")
body += r'''
int main(void)
{
    struct mi_bucket b = {0};
    char name[32];
    assert(mi_size_bucket(16*1024)==0);
    assert(mi_size_bucket(16*1024+1)==1);
    assert(mi_size_bucket(256*1024)==1);
    assert(mi_size_bucket(256*1024+1)==2);
    assert(mi_size_bucket(512*1024)==2);
    assert(mi_size_bucket(512*1024+1)==3);
    mi_add(&b, 50);
    mi_add(&b, 60);
    assert(b.count==2 && b.peak_ns==60 && b.sum_ns==110);
    b.sum_ns=UINT64_MAX-1; b.count=UINT64_MAX;
    mi_add(&b, 70);
    assert(b.sum_ns==UINT64_MAX && b.count==UINT64_MAX && b.peak_ns==70);
    mi_clear_locked();
    assert(mi_generation==2);
    mi_rotate_locked(NSEC_PER_SEC);
    mi_add(&mi_window[0].bucket[0][0][0][0], 123);
    mi_add(&mi_daily.bucket[0][0][0][0], 123);
    mi_rotate_locked(60*NSEC_PER_SEC);
    assert(mi_window[0].bucket[0][0][0][0].count==1);
    mi_rotate_locked(61*NSEC_PER_SEC);
    assert(mi_window[0].bucket[0][0][0][0].count==0);
    assert(mi_window[1].bucket[0][0][0][0].count==1);
    mi_rotate_locked(181*NSEC_PER_SEC);
    assert(mi_window[1].bucket[0][0][0][0].count==0);
    assert(mi_daily.bucket[0][0][0][0].count==1);
    mi_generation=UINT32_MAX;
    mi_clear_locked();
    assert(mi_generation==1 && mi_daily.bucket[0][0][0][0].count==0);
    mi_range_name(name,sizeof(name),mi_threshold,0);
    assert(!strcmp(name,"0-1"));
    mi_range_name(name,sizeof(name),mi_threshold,1);
    assert(!strcmp(name,"1-10"));
    mi_range_name(name,sizeof(name),mi_threshold,4);
    assert(!strcmp(name,"100+"));
    puts("PASS actual F2FS helpers: size bins, exact counting, overflow saturation, window rollover/expiration, generation reset and ABI labels");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    source = pathlib.Path(d) / 'test.c'
    exe = pathlib.Path(d) / 'test'
    source.write_text(body)
    subprocess.run([os.environ.get('CC', 'cc'), '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-no-pie', str(source), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
assert 'CONFIG_F2FS_XIAOMI_IOSTAT_ENHANCE=y' in (root / 'arch/arm64/configs/venus_bsp618_defconfig').read_text()
assert 'f2fs-$(CONFIG_F2FS_XIAOMI_IOSTAT_ENHANCE) += mi_iostat_enhance.o' in (root / 'fs/f2fs/Makefile').read_text()
assert 'mi_iostat_enhance_complete(bio, iostat_ctx);' in (root / 'fs/f2fs/iostat.c').read_text()
print("PASS built-in configuration and native completion integration")
