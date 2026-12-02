#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual MiNet v1 control and idle code on the host."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
source = (root / "net/minet/minet.c").read_text()


def cut(start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


program = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define IFNAMSIZ 16
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define struct_size(p,m,c) (sizeof(*(p)) + sizeof(*(p)->m)*(c))
#define WRITE_ONCE(a,b) ((a)=(b))
#define GFP_KERNEL 0
#define GFP_ATOMIC 0
#define HZ 250
#define NSEC_PER_SEC 1000000000ULL
#define spin_lock_bh(l) ((void)0)
#define spin_unlock_bh(l) ((void)0)
#define kmalloc(b,g) malloc(b)
#define kfree(p) free(p)
#define mod_delayed_work(q,w,t) ((void)0)
struct sk_buff { int dummy; };
struct work_struct { int dummy; };
struct nlattr { size_t size; void *body; };
struct genl_info { struct nlattr *attrs[5]; };
#define nla_data(a) ((a)->body)
#define nla_len(a) ((a)->size)
static u64 now;
static u64 ktime_get_boottime_ns(void) { return now; }
"""
program += cut("enum { SET_APPS", "struct flow {")
program += cut("struct tc_app_request", "static_assert")
program += cut("static struct tc_config tc", "static struct delayed_work")
program += cut("static bool idle_active;", "static int send_msg").replace("static bool stopping;", "")
program += r"""
struct msg {
    u8 cmd, attr, data[3000];
    size_t len;
};
static struct msg msgs[16];
static unsigned sent;
static int send_msg(struct genl_info *info, u8 cmd, u8 attr, const void *body,
                    size_t size, int gfp)
{
    struct msg *m;
    assert(sent < ARRAY_SIZE(msgs) && size <= sizeof(msgs[0].data));
    m = &msgs[sent++];
    m->cmd = cmd;
    m->attr = attr;
    m->len = size;
    memcpy(m->data, body, size);
    return 0;
}
"""
program += cut("static bool valid_app_request", "/* Allocate an entire add request")
program += cut("static void idle_event", "static int before_command")
program += r"""
int main(void)
{
    struct nlattr attr = {};
    struct genl_info info = {.attrs={[1]=&attr}};
    struct { struct app_request hdr; u32 uid; } ar = {{1, ADD, 1}, 10400};
    struct tc_app_request req = {.operation=ADD, .flags=1};
    struct tc_config cfg = {.enabled=1, .mask=12};
    struct idle_report event;
    u32 parts;

    assert(sizeof(struct flow_data)==56 && sizeof(struct flow_report)==12);
    assert(sizeof(struct tc_dump)==92 && sizeof(event)==48);
    attr.body=&ar; attr.size=sizeof(ar);
    assert(valid_app_request(&attr));
    attr.size--;
    assert(!valid_app_request(&attr));
    ar.hdr.count=UINT32_MAX; attr.size=sizeof(ar);
    assert(!valid_app_request(&attr));
    assert(!valid_app_request(NULL));

    attr.body=&req; attr.size=sizeof(req);
    for (req.uid=1; req.uid<=MAX_APPS; req.uid++)
        assert(set_tc_app(NULL,&info)==0);
    assert(set_tc_app(NULL,&info)==-ENOSPC && tc_count==MAX_APPS);
    req.uid=1; req.flags=2;
    assert(set_tc_app(NULL,&info)==0 && tc_apps[0].flags==3);
    req.operation=DELETE; req.flags=1;
    assert(set_tc_app(NULL,&info)==0 && tc_apps[0].flags==2);
    req.flags=2;
    assert(set_tc_app(NULL,&info)==0 && tc_apps[0].uid==2 && tc_count==511);

    attr.body=&cfg; attr.size=sizeof(cfg); now=NSEC_PER_SEC;
    assert(set_tc(NULL,&info)==0 && tc.enabled==1);
    assert(msgs[0].cmd==IDLE_EVENT && msgs[0].len==sizeof(event));
    memcpy(&event,msgs[0].data,sizeof(event));
    assert(event.active && !strcmp(event.label,"tc_high"));
    now+=NSEC_PER_SEC*2;
    idle_refresh(10400);
    idle_timeout(NULL);
    assert(sent==2);
    now+=NSEC_PER_SEC*4;
    idle_refresh(10401);
    assert(sent==4);
    memcpy(&event,msgs[2].data,sizeof(event));
    assert(!event.active && event.time_ns==6*NSEC_PER_SEC);
    memcpy(&event,msgs[3].data,sizeof(event));
    assert(event.active && event.uid==10401);

    sent=0;
    assert(dump_tc(NULL,&info)==0 && sent==3);
    assert(msgs[0].attr==3 && msgs[0].len==92);
    assert(msgs[1].attr==4 && msgs[1].len==8+511*5);
    memcpy(&parts,msgs[2].data,4);
    assert(msgs[2].attr==2 && parts==3);
    puts("PASS MiNet ABI, request bounds, TC table, idle transitions, multipart dump");
}
"""
with tempfile.TemporaryDirectory() as temp:
    src = Path(temp) / "test.c"
    exe = Path(temp) / "test"
    src.write_text(program)
    subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Werror", "-no-pie",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
