#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise minimal BE-rate cache against real BTFM callbacks."""
from pathlib import Path
import tempfile,subprocess,os
s=(Path(__file__).resolve().parents[4]/'drivers/bluetooth/btfm_slim_codec.c').read_text()
a=s.index('static void btfm_slim_dai_shutdown(')
b=s.index('/* This function will be called once during boot up */',a)
pre=r'''
#include <stdio.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
enum { BTFM_FM_SLIM_TX, BTFM_BT_SCO_SLIM_TX, BTFM_BT_SCO_A2DP_SLIM_RX, BTFM_BT_SPLIT_A2DP_SLIM_RX, BTFM_SLIM_NUM_CODEC_DAIS };
#define BTFM_SLIM_PGD_PORT_LAST 255
#define BTFMSLIM_INFO(...) ((void)0)
#define BTFMSLIM_DBG(...) ((void)0)
#define BTFMSLIM_ERR(...) ((void)0)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,y) ((x)=(y))
struct btfmslim_ch {int id,port;};
struct btfmslim {unsigned sample_rate,dai_rate[BTFM_SLIM_NUM_CODEC_DAIS];struct btfmslim_ch *rx_chs,*tx_chs;};
struct dev {void *platform_data;};
struct snd_soc_dai {struct dev *dev;int id;const char *name;};
struct runtime {unsigned rate;};
struct snd_pcm_substream {struct runtime *runtime;};
struct snd_pcm_hw_params {unsigned rate,channels;};
#define params_rate(p) ((p)->rate)
#define params_channels(p) ((p)->channels)
static int bt_soc_enable_status;
static unsigned sent_rate,removed_rate,open_count,close_count;
static int open_error;
static int btfm_slim_enable_ch(struct btfmslim*b,struct btfmslim_ch*c,uint8_t rx,uint32_t rate,uint8_t grp,uint8_t n)
{assert(b->sample_rate==rate);sent_rate=rate;open_count++;return open_error;}
static int btfm_slim_disable_ch(struct btfmslim*b,struct btfmslim_ch*c,uint8_t rx,uint8_t grp,uint8_t n)
{removed_rate=b->sample_rate;close_count++;return 0;}
static int btfm_slim_hw_deinit(struct btfmslim*b){return 0;}
'''
test=r'''
int main(void){
 struct btfmslim_ch rx[]={{BTFM_BT_SCO_A2DP_SLIM_RX,16},{BTFM_SLIM_NUM_CODEC_DAIS,255}};
 struct btfmslim_ch tx[]={{BTFM_BT_SCO_SLIM_TX,0},{BTFM_SLIM_NUM_CODEC_DAIS,255}};
 struct btfmslim b={.rx_chs=rx,.tx_chs=tx};struct dev d={&b};
 struct snd_soc_dai rd={&d,BTFM_BT_SCO_A2DP_SLIM_RX,"rx"},td={&d,BTFM_BT_SCO_SLIM_TX,"tx"};
 struct runtime fe={48000};struct snd_pcm_substream sub={&fe};
 struct snd_pcm_hw_params r={96000,2},t={8000,1};
 assert(!btfm_slim_dai_hw_params(&sub,&r,&rd));assert(!btfm_slim_dai_hw_params(&sub,&t,&td));
 assert(!btfm_slim_dai_prepare(&sub,&rd)&&sent_rate==96000&&bt_soc_enable_status);
 assert(!btfm_slim_dai_prepare(&sub,&td)&&sent_rate==8000);
 assert(b.dai_rate[rd.id]==96000&&b.dai_rate[td.id]==8000);
 btfm_slim_dai_shutdown(&sub,&rd);assert(removed_rate==96000&&b.dai_rate[rd.id]==0&&b.dai_rate[td.id]==8000);
 assert(btfm_slim_dai_prepare(&sub,&rd)==-EINVAL);
 r.rate=88200;assert(!btfm_slim_dai_hw_params(&sub,&r,&rd));assert(!btfm_slim_dai_prepare(&sub,&rd)&&sent_rate==88200);
 r.rate=44100;assert(!btfm_slim_dai_hw_params(&sub,&r,&rd));open_error=-EIO;
 assert(btfm_slim_dai_prepare(&sub,&rd)==-EIO);
 open_error=0;assert(!btfm_slim_dai_prepare(&sub,&rd)&&sent_rate==44100);
 btfm_slim_dai_shutdown(&sub,&td);assert(removed_rate==8000);
 puts("PASS: actual BTFM minimal BE rate cache, FE48/BE96, TX8, 44.1/88.2k, close rate, errors");
}
'''
with tempfile.TemporaryDirectory(prefix='venus-btfm-minimal-') as t:
 c=Path(t)/'test.c';e=Path(t)/'test';c.write_text(pre+s[a:b]+test)
 subprocess.run([os.getenv('CC','cc'),'-std=gnu11','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined','-fno-sanitize-recover=all','-no-pie',str(c),'-o',str(e)],check=True)
 subprocess.run([str(e)],check=True)
