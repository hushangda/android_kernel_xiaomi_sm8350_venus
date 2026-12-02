#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the real NFC/eSE cold-reset state machine with a mocked bus."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
src = (root / "drivers/nfc/qti/nfc_common.c").read_text()
header = (root / "drivers/nfc/qti/nfc_common.h").read_text()

def section(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]

pre = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define GFP_DMA 0
#define GFP_KERNEL 0
#define ENOIOCTLCMD 515
#define NCI_HDR_LEN 3
#define NCI_PAYLOAD_IDX 3
#define COLD_RESET_CMD_LEN 3
#define COLD_RESET_RSP_LEN 4
#define COLD_RESET_RSP_GID 0x4f
#define COLD_RESET_OID 0x1e
#define COLD_RESET_TIMEOUT_MS 2000
#define PLATFORM_IF_I2C 0
#define PLATFORM_IF_I3C 1
#define ESE_POWER_ON 0
#define ESE_POWER_OFF 1
#define ESE_COLD_RESET 2
#define ESE_POWER_STATE 3
#define READ_ONCE(x) (x)
#define smp_store_release(p,v) (*(p)=(v))
#define smp_load_acquire(p) (*(p))
#define spin_lock_irqsave(l,f) do{(f)=0;assert(!*(l));*(l)=1;}while(0)
#define spin_unlock_irqrestore(l,f) do{(void)(f);assert(*(l));*(l)=0;}while(0)
#define wake_up_interruptible(w) ((void)(w))
#define pr_err_ratelimited(...) ((void)0)
#define pr_err(...) ((void)0)
#define pr_debug(...) ((void)0)
#define kmalloc(n,f) malloc(n)
#define kfree(p) free(p)
#define msecs_to_jiffies(n) (n)
#define usleep_range(a,b) ((void)0)
#define gpio_get_value(x) (x)
#define gpio_set_value(g,v) ((g)=(v))
typedef int spinlock_t;
typedef int wait_queue_head_t;
static int mutex_trylock(int *m){if(*m)return 0;*m=1;return 1;}
static void mutex_unlock(int *m){assert(*m);*m=0;}
'''
# Use the driver's real state layout, including the signed status field.
state = section(header, "struct cold_reset {", "/* Device specific structure */")
mock = r'''
struct nfc_dev {
 struct cold_reset cold_reset;
 int interface, read_mutex, read_wq;
 struct { int ven, irq; } gpio;
 bool nfc_ven_enabled,is_ese_session_active;
 int (*nfc_read)(struct nfc_dev *,char *,size_t);
 struct {int (*nfc_read_direct)(struct nfc_dev *,char *,size_t);} i3c_dev;
 int (*nfc_enable_intr)(struct nfc_dev *);
 int (*nfc_disable_intr)(struct nfc_dev *);
};
static int reads, sends, enables, disables, mode, wait_mode;
static const char *bus;
static size_t bus_len;
static int read_error;
static int mock_read(struct nfc_dev *d,char *p,size_t n)
{
 reads++;
 if(read_error) return read_error;
 if(n>bus_len)return -EIO;
 memcpy(p,bus,n);bus+=n;bus_len-=n;
 return (int)n;
}
static int enable(struct nfc_dev*d){enables++;return 0;}
static int disable(struct nfc_dev*d){disables++;return 0;}
static bool nfc_handle_cold_reset_rsp(struct nfc_dev *,const char *,size_t);
static int send_cold_reset_cmd(struct nfc_dev *d)
{
 static const char reply[]={0x4f,0x1e,1,0};
 sends++;
 assert(d->cold_reset.rsp_pending); /* fast response during write */
 if(mode==1)nfc_handle_cold_reset_rsp(d,reply,sizeof(reply));
 if(mode==2)return -EIO;
 if(mode==3)return 1;
 return COLD_RESET_CMD_LEN;
}
#define wait_event_interruptible_timeout(w,c,t) ((c)?1:wait_mode)
'''
func = section(src, "static void nfc_cold_reset_power_lost(", "int configure_gpio(")
func += section(src, "static int nfc_cold_reset_begin(", "/*\n * Power management of the eSE")
# Test in the same translation unit; keep the real public signature.
mock = mock.replace("static bool nfc_handle_cold_reset_rsp(", "bool nfc_handle_cold_reset_rsp(")
power = section(src, "static int nfc_ese_pwr(", "/*\n * nfc_ioctl_power_states()")
test = r'''
int main(void)
{
 struct nfc_dev d={.gpio.ven=1,.nfc_read=mock_read,.i3c_dev.nfc_read_direct=mock_read,.nfc_enable_intr=enable,.nfc_disable_intr=disable};
 struct cold_reset *r=&d.cold_reset;u32 seq,old;
 const char reply[]={0x4f,0x1e,1,0};
 const char hdr[]={0x4f,0x1e,1};
 const char nonzero[]={0x4f,0x1e,1,(char)0xfe};
 const char malformed[]={0x4f,0x1e,2,0,1};
 const char other[]={0x40,0,1,0};
 assert(!nfc_cold_reset_begin(r,&seq));
 assert(r->status==-EINPROGRESS && r->rsp_pending);
 assert(nfc_cold_reset_begin(r,&old)==-EBUSY);
 assert(!nfc_handle_cold_reset_rsp(&d,other,sizeof(other)));
 assert(!nfc_handle_cold_reset_rsp(&d,hdr,2));
 assert(nfc_handle_cold_reset_rsp(&d,reply,sizeof(reply)));
 assert(!r->rsp_pending&&r->status==0&&reads==0);
 assert(!nfc_cold_reset_begin(r,&seq));
 bus=nonzero+3;bus_len=1;
 assert(nfc_handle_cold_reset_rsp(&d,hdr,sizeof(hdr)));
 assert(r->status==254&&reads==1);
 assert(!nfc_cold_reset_begin(r,&seq));
 assert(nfc_handle_cold_reset_rsp(&d,malformed,sizeof(malformed)));
 assert(r->status==-EPROTO);
 assert(!nfc_cold_reset_begin(r,&seq));
 read_error=-EREMOTEIO;
 assert(nfc_handle_cold_reset_rsp(&d,hdr,sizeof(hdr)));
 assert(r->status==-EREMOTEIO);
 read_error=0;
 assert(!nfc_cold_reset_begin(r,&old));
 nfc_cold_reset_power_lost(&d);
 assert(!r->rsp_pending&&r->status==-ENODEV);
 assert(!nfc_cold_reset_begin(r,&seq));
 nfc_cold_reset_finish(r,old,0);
 assert(r->rsp_pending&&r->status==-EINPROGRESS);
 nfc_cold_reset_finish(r,seq,-EIO);
 assert(!r->rsp_pending&&r->status==-EIO);

 r->is_nfc_enabled=true;mode=1;
 assert(nfc_ese_cold_reset(&d)==0&&!r->rsp_pending);
 mode=2;assert(nfc_ese_cold_reset(&d)==-EIO&&!r->rsp_pending);
 mode=3;assert(nfc_ese_cold_reset(&d)==-EIO&&!r->rsp_pending);
 mode=0;wait_mode=0;
 assert(nfc_ese_cold_reset(&d)==-ETIMEDOUT&&r->rsp_pending);
 old=sends;assert(nfc_ese_cold_reset(&d)==-EBUSY&&sends==(int)old);
 assert(nfc_handle_cold_reset_rsp(&d,reply,sizeof(reply))&&!r->rsp_pending);
 mode=0;wait_mode=-EINTR;
 assert(nfc_ese_cold_reset(&d)==-EINTR&&r->rsp_pending);
 nfc_cold_reset_power_lost(&d);
 r->is_nfc_enabled=false;d.gpio.irq=1;bus=reply;bus_len=sizeof(reply);
 assert(nfc_ese_cold_reset(&d)==0&&enables==1&&disables==1&&!d.read_mutex);
 d.gpio.irq=0;wait_mode=0;
 assert(nfc_ese_cold_reset(&d)==-ETIMEDOUT&&r->rsp_pending&&!d.read_mutex);
 d.gpio.irq=1;bus=reply;bus_len=sizeof(reply);old=sends;
 assert(nfc_ese_cold_reset(&d)==-EAGAIN&&!r->rsp_pending&&sends==(int)old);
 d.gpio.ven=0;assert(!nfc_ese_pwr(&d,ESE_POWER_ON)&&d.gpio.ven&&d.is_ese_session_active&&!d.nfc_ven_enabled);
 assert(!nfc_ese_pwr(&d,ESE_POWER_ON)&&!d.nfc_ven_enabled);
 assert(!nfc_ese_pwr(&d,ESE_POWER_OFF)&&!d.gpio.ven&&!d.is_ese_session_active);
 puts("PASS: actual NFC/eSE reset state, early reply, signed errno, exact read, malformed frame, stale sequence, timeout, late drain, direct/reader ownership and repeated power vote");
 return 0;
}
'''
# Both I2C and I3C expose identical scalar ioctl numbers to compat tasks.
for f in ["nfc_i2c_drv.c", "nfc_i3c_drv.c"]:
    source = (root / "drivers/nfc/qti" / f).read_text()
    assert ".compat_ioctl = nfc_dev_ioctl," in source
with tempfile.TemporaryDirectory(prefix="venus-nfc-ese-") as t:
    c = Path(t) / "test.c"
    exe = Path(t) / "test"
    c.write_text(pre + state + mock + func + power + test)
    subprocess.run([os.getenv("CC", "cc"), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-sign-compare", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
