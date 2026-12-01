#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the actual RTAC ADM table lifecycle with fixed-size mock DSP metadata."""
from pathlib import Path
import os,re,subprocess,tempfile
root=Path(__file__).resolve().parents[4]
s=(root/'techpack/audio/dsp/rtac.c').read_text()
a=s.index('static void add_popp('); b=s.index('void rtac_update_afe_topology(',a)
c=s.index('void rtac_add_adm_device(');d=s.index('/* Voice Info */',c)
h=(root/'techpack/audio/include/dsp/rtac.h').read_text()
decl=h[h.index('struct rtac_popp_data {'):h.index('void rtac_add_adm_device(')]
pre=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
typedef uint32_t u32;typedef int32_t s32;
#define RTAC_MAX_ACTIVE_DEVICES 15
#define RTAC_MAX_ACTIVE_POPP 8
#define WARN_ON_ONCE(x) (x)
#define pr_debug(...) ((void)0)
#define pr_err(...) ((void)0)
#define mutex_lock(p) ((void)(p))
#define mutex_unlock(p) ((void)(p))
static int rtac_adm_mutex;
static unsigned q6asm_get_asm_topology(unsigned i){return 0x1000+i;}
static unsigned q6asm_get_asm_app_type(unsigned i){return 0x11130+i;}
static unsigned adm_get_topology_for_port_from_copp_id(unsigned p,unsigned c){return p+c;}
static unsigned afe_get_topology(unsigned p){return p+1;}
'''
test=r'''
int main(void) {
 for(unsigned i=0;i<15;i++)rtac_add_adm_device(0x9020+i,i,0,1,0x11131,15);
 assert(rtac_adm_data.num_of_dev==15);
 for(unsigned j=2;j<=8;j++)rtac_add_adm_device(0x9020,0,0,j,0x11131,15);
 assert(rtac_adm_data.device[0].num_of_popp==8);
 rtac_add_adm_device(0x9021,1,0,2,0x11134,15);
 assert(rtac_adm_data.device[1].num_of_popp==2);
 rtac_add_adm_device(0x9021,1,0,2,0x11134,15);
 assert(rtac_adm_data.device[1].num_of_popp==2);
 rtac_remove_popp_from_adm_devices(1);
 assert(rtac_adm_data.device[0].num_of_popp==7);
 assert(rtac_adm_data.device[0].popp[0].popp==2);
 assert(rtac_adm_data.device[0].popp[0].app_type==0x11132);
 assert(rtac_adm_data.device[0].popp[6].popp==8);
 assert(rtac_adm_data.device[0].popp[7].app_type==0);
 assert(rtac_adm_data.device[1].popp[0].app_type==0x11132);
 rtac_remove_adm_device(0x9020,0);
 assert(rtac_adm_data.num_of_dev==14&&rtac_adm_data.device[0].copp==1);
 rtac_remove_adm_device(0x902e,14);
 assert(rtac_adm_data.num_of_dev==13&&!rtac_adm_data.device[13].topology_id);
 for(unsigned i=1;i<14;i++)rtac_remove_adm_device(0x9020+i,i);
 assert(!rtac_adm_data.num_of_dev);
 struct rtac_adm zero={0};assert(!memcmp(&zero,&rtac_adm_data,sizeof(zero)));
 puts("PASS: actual RTAC device/POPP capacity, full records, app_type, dedup, removal/zeroing");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='venus-rtac-') as t:
 p=Path(t)/'test.c';e=Path(t)/'test'
 p.write_text(pre+decl+'\nstatic struct rtac_adm rtac_adm_data;\n'+s[a:b]+s[c:d]+test)
 subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-sign-compare','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(p),'-o',str(e)],check=True)
 subprocess.run([str(e)],check=True)
