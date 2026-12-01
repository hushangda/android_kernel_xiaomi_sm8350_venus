#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise actual Venus AFE/ADM key matching and explicit absence handling."""
from pathlib import Path
import os,subprocess,tempfile
root=Path(__file__).resolve().parents[4]
adm=(root/'techpack/audio/dsp/q6adm.c').read_text()
afe=(root/'techpack/audio/dsp/q6afe.c').read_text()
def section(s,a,b):
 i=s.index(a);return s[i:s.index(b,i)]
pre=r'''
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
typedef uint32_t u32; typedef uint16_t u16;
#define MAX_COPPS_PER_PORT 8
#define MAX_PATH_TYPE 2
#define atomic_read(p) (*(p))
#define pr_debug(...) ((void)0)
#define pr_err(...) ((void)0)
#define pr_warn(...) ((void)0)
#define pr_warn_ratelimited(...) ((void)0)
#define pr_info_ratelimited(...) ((void)0)
#define mutex_lock(p) ((void)(p))
#define mutex_unlock(p) ((void)(p))
enum {ADM_AUDPROC_CAL,ADM_LSM_AUDPROC_CAL,ADM_AUDPROC_PERSISTENT_CAL,ADM_LSM_AUDPROC_PERSISTENT_CAL,ADM_AUDVOL_CAL};
enum {AFE_COMMON_RX_CAL,AFE_COMMON_TX_CAL,AFE_LSM_TX_CAL,AFE_AANC_CAL};
#define MSM_AFE_PORT_TYPE_TX 1
#define MSM_AFE_PORT_TYPE_RX 0
struct audio_cal_info_audproc {int path, app_type, acdb_id, sample_rate;};
struct audio_cal_info_audvol {int path,app_type,acdb_id;};
struct audio_cal_info_afe {int acdb_id,sample_rate;};
struct cal_block_data {void *cal_info;bool stale;int buffer_number;struct {size_t size;} cal_data;struct cal_block_data *list;};
struct list_head {struct cal_block_data *first;};
#define list_for_each_entry(block,head,member) for ((block)=(head)->first;(block);(block)=(block)->member)
#define list_for_each_safe(ptr,next,head) for (ptr=(struct list_head *)(head)->first;ptr && (next=(struct list_head *)((struct cal_block_data *)ptr)->list,1);ptr=next)
#define list_entry(ptr,typ,member) ((typ*)(ptr))
struct cal_type_data {int lock; struct list_head cal_blocks;};
static bool cal_utils_is_cal_stale(struct cal_block_data *b){return b->stale;}
static void cal_utils_mark_cal_used(struct cal_block_data *b){b->stale=true;}
static struct cal_block_data*cal_utils_get_only_cal_block(struct cal_type_data *c){return c->cal_blocks.first;}
struct {struct {int cnt[1][8],acdb_id[1][8],topology[1][8],rate[1][8],bit_width[1][8],token[1][8],channels[1][8],mode[1][8],session_type[1][8],app_type[1][8];} copp;
struct cal_type_data *cal_data[5];} this_adm;
struct {int dev_acdb_id[1];unsigned afe_sample_rates[1];struct cal_type_data *cal_data[4];} this_afe;
static int q6audio_get_port_index(int p){return p==0xb021||p==0x9020?0:-1;}
static int q6afe_is_afe_lsm_port(int p){return p==0xb021;}
static int afe_get_port_type(int p){return p==0xb021?MSM_AFE_PORT_TYPE_TX:MSM_AFE_PORT_TYPE_RX;}
static void afe_send_cal_spkr_prot_tx(int p){}
static void afe_send_cal_spkr_prot_rx(int p){}
static int remap_ret,send_ret,send_count;static struct cal_block_data *sent;
static int remap_cal_data(struct cal_block_data *b,int c){return remap_ret;}
static int afe_send_cal_block(int p,struct cal_block_data *b){send_count++;sent=b;return send_ret;}
'''
test=r'''
int main(void) {
 struct audio_cal_info_audproc wrong={0,0x11131,124,48000},exact={0,0x11131,15,48000},rate={0,0x11131,15,96000};
 struct cal_block_data a={.cal_info=&wrong,.cal_data.size=12,.buffer_number=0},b={.cal_info=&exact,.cal_data.size=16,.buffer_number=2},c={.cal_info=&exact,.cal_data.size=0,.buffer_number=0},d={.cal_info=&rate,.cal_data.size=20,.buffer_number=0};
 a.list=&d;d.list=&b;b.list=&c;
 struct cal_type_data t={.cal_blocks.first=&a};this_adm.cal_data[ADM_AUDPROC_CAL]=&t;
 assert(adm_find_cal(ADM_AUDPROC_CAL,0,0x11131,15,48000)==&b);
 assert(adm_find_cal_by_buf_number(0,ADM_AUDPROC_CAL,0,0x11131,15,48000)==&c);
 assert(adm_find_cal_by_buf_number(1,ADM_AUDPROC_CAL,0,0x11131,15,48000)==&b);
 b.stale=true;c.stale=true;
 assert(!adm_find_cal_by_buf_number(0,ADM_AUDPROC_CAL,0,0x11131,15,48000));
 assert(!adm_find_cal(ADM_AUDPROC_CAL,0,0x11134,15,48000));
 this_adm.copp.cnt[0][0]=1;this_adm.copp.topology[0][0]=10;this_adm.copp.rate[0][0]=48000;this_adm.copp.bit_width[0][0]=24;this_adm.copp.channels[0][0]=2;this_adm.copp.app_type[0][0]=0x11131;this_adm.copp.acdb_id[0][0]=15;
 assert(adm_get_idx_if_copp_exists(0,10,0,48000,24,0x11131,0,0,2,15)==0);
 assert(adm_get_idx_if_copp_exists(0,10,0,48000,24,0x11131,0,0,2,124)<0);
 this_adm.copp.token[0][0]=3;
 assert(adm_get_idx_if_copp_exists(0,10,0,48000,24,0x11134,0,3,2,15)==0);
 assert(adm_get_idx_if_copp_exists(0,10,0,48000,24,0x11134,0,3,2,124)<0);
 this_adm.copp.cnt[0][0]=0;
 assert(adm_get_idx_if_copp_exists(0,10,0,48000,24,0x11134,0,3,2,15)<0);
 struct audio_cal_info_afe af={179,16000},other={149,16000};
 struct cal_block_data x={.cal_info=&other,.cal_data.size=32},y={.cal_info=&af,.cal_data.size=0},z={.cal_info=&af,.cal_data.size=56384};
 x.list=&y;
 struct cal_type_data tx={.cal_blocks.first=&x},lsm={.cal_blocks.first=&z};
 this_afe.cal_data[AFE_COMMON_TX_CAL]=&tx;this_afe.cal_data[AFE_LSM_TX_CAL]=&lsm;
 this_afe.dev_acdb_id[0]=179;this_afe.afe_sample_rates[0]=16000;
 bool absent=false;
 assert(send_afe_cal_type(AFE_COMMON_TX_CAL,0xb021,&absent)==-ENODATA&&absent&&!send_count);
 afe_send_cal(0xb021);assert(send_count==1&&sent==&z&&z.stale);
 z.stale=false;y.cal_data.size=32;send_ret=-ENOENT;send_count=0;
 afe_send_cal(0xb021);assert(send_count==1&&sent==&y&&!y.stale&&!z.stale);
 send_ret=0;remap_ret=-EIO;send_count=0;
 afe_send_cal(0xb021);assert(!send_count&&!y.stale&&!z.stale);
 puts("PASS: exact ADM tuple/buffer, live COPP+ACDB key, explicit AFE empty, real LSM fallback, no fallback on transport or DSP error");
}
'''
src=pre+section(adm,'static int adm_get_idx_if_single_copp_exists(','static int adm_get_next_available_copp(')+section(adm,'static bool adm_cal_matches(','static int adm_remap_and_send_cal_block(')+section(afe,'static struct cal_block_data *afe_find_cal(','int afe_turn_onoff_hw_mad(')+test
with tempfile.TemporaryDirectory(prefix='venus-audio-key-') as tmp:
 c=Path(tmp)/'test.c';exe=Path(tmp)/'test';c.write_text(src)
 subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-sign-compare','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(c),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
