/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Replay the sparse wake-3 ledger's known FIFO boundaries through the real
 * refill code. It does not invent timings for unrecorded successful refills or
 * model DSP hardware lead. live_host separately exercises the entire FSM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../AudioLive.c"
#include "../AudioSha256.h"

static unsigned checks;
#define CHECK(x) do {++checks; if (!(x)) {fprintf(stderr,"prime:%d: %s\n",__LINE__,#x); exit(1);}} while (0)
typedef struct {unsigned seq, epoch, mode, out, before, after, want, got, inflight;} Recorded;
#include "prime_ledger.h"
static AudioLiveShared shared;
static AudioLive live;
static AudioLedger events;
static int16_t out[AUDIO_LIVE_RING*2], in[AUDIO_LIVE_MIC_RING], pcm[AUDIO_LIVE_RING*2];
static uint8_t dma[AUDIO_DMA_BYTES];

static void init(void)
{
    memset(&live,0,sizeof live); memset(&events,0,sizeof events);
    audio_live_shared_init(&shared,out,in,AUDIO_Q15_ONE);
    live.sh=&shared; live.ledger=&events; live.cfg.level=9;
    live.ops.dma=dma; live.ops.dma_bytes=sizeof dma;
    live.spk_mode=SpkQuiet;
    CHECK(!audio_chain_init(&live.chain,4));
    for(unsigned n=0;n<AUDIO_LIVE_RING*2;++n) pcm[n]=(n&1)?-1000:1000;
    audio_live_running(&shared,1,0); shared.accepting=1;
    live.ledger_epoch=shared.epoch;
}
static void fill(unsigned n)
{
    unsigned f=audio_ring_fill(&shared.out);
    if(f>n) CHECK(audio_ring_skip(&shared.out,f-n)==f-n);
    else CHECK(audio_ring_write(&shared.out,pcm,n-f)==n-f);
    CHECK(audio_ring_fill(&shared.out)==n);
}
static void boundaries(void)
{
    init();
    shared.have_sound=1; shared.have_pcm=1; shared.sound_at=123;
    shared.out.head=shared.out.tail=UINT32_MAX-100;
    fill(720);
    audio_live_running(&shared,0,0); audio_live_running(&shared,1,0);
    CHECK(!shared.have_sound && !shared.have_pcm && !shared.sound_at);
    const uint32_t boundary=shared.output_head;
    int wake=0;
    CHECK(audio_live_play(&shared,pcm,240,200,&wake)==240);
    AudioDspGuard guard={0}; guard.state=AdgWait;
    live.guard=&guard;
    (void)audio_live_tick(&live,0,201);
    CHECK(shared.out.tail==boundary && audio_ring_fill(&shared.out)==240);
    CHECK(shared.have_pcm && !live.spk_primed); /* current PCM survived owner noticing StartIO late */
    init(); shared.have_sound=1; /* stale history and silent DONE cannot prime */
    fill(AUDIO_LIVE_START_FRAMES); CHECK(!spk_has_prefill(&live));
    fill(0);
    for(unsigned n=1;n<=12;++n) {
        CHECK(audio_live_play(&shared,pcm,240,n*5,&wake)==240);
        fill_period(&live,0,4); /* silent transport keeps running without consuming prefill */
        CHECK(audio_ring_fill(&shared.out)==n*240);
        CHECK(spk_has_prefill(&live)==(n==12));
    }
    CHECK(!live.spk_drift.samples && !live.underruns);
    ++shared.epoch; CHECK(!spk_has_prefill(&live)); /* StartIO during an owner tick cannot use its old arm */
}
static void replay(void)
{
    unsigned epoch=0, credit=0, old_u=0, old_missing=0, tails=0, tail_frames=0, cold=0, warm=0;
    for(unsigned n=0;n<sizeof recorded/sizeof recorded[0];++n) {
        const Recorded *r=&recorded[n];
        if(r->epoch!=epoch) {init(); epoch=r->epoch; credit=0;}
        if(r->out && r->before>2400) {
            ++cold; fill(r->before); shared.have_pcm=1;
            if(r->before<2880) {CHECK(!spk_has_prefill(&live)); fill(2880);}
            CHECK(spk_has_prefill(&live));
            credit=audio_ring_fill(&shared.out)-r->before;
            live.prime_left=AUDIO_LIVE_DEPTH;
        } else if(r->out && !credit) {
            /* Three warm starts each have 1680 producer frames by the old
             * +39 ms short read and 2880 by the old +62/63 ms short read.
             * Their earlier successful reads are included by conservation. */
            ++warm; fill(1680); shared.have_pcm=1;
            CHECK(!spk_has_prefill(&live)); fill(2880); CHECK(spk_has_prefill(&live));
            live.prime_left=4;
            for(unsigned b=3;b;--b) take_period(&live,b);
            CHECK(audio_ring_fill(&shared.out)==1440 && !live.underruns);
            ++n; /* the pair is one deferred audible start, not two new epochs */
            CHECK(n<sizeof recorded/sizeof recorded[0] && recorded[n].epoch==epoch);
            old_u+=2; old_missing+=480;
            continue;
        }
        live.spk_mode=r->mode; live.spk_primed=1; shared.want_out=r->out;
        live.pump.in_flight=r->inflight;
        const unsigned u=live.underruns;
        if(r->out) {
            fill(r->before+credit);
            take_period(&live,AUDIO_LIVE_DEPTH-r->inflight);
            CHECK(live.underruns==u && !live.skipped);
            credit=audio_ring_fill(&shared.out)-r->after;
            old_u+=r->got<r->want; old_missing+=r->want-r->got;
        } else {
            fill(r->before); live.prime_left=0; drift_reset(&live.spk_drift);
            const uint64_t missing=shared.out.underruns;
            take_period(&live,AUDIO_LIVE_DEPTH-r->inflight);
            CHECK(live.underruns==u+1);
            CHECK(shared.out.underruns==r->want-r->got+missing);
            ++tails; tail_frames+=r->want-r->got;
        }
    }
    CHECK(cold==4 && warm==3 && old_u==18 && old_missing==5280);
    CHECK(tails==13 && tail_frames==6000);
    printf("PASS wake-3 sparse replay: cold=%u warm=%u active old=%u/%u corrected=0; raw tails=%u/%u preserved\n",cold,warm,old_u,old_missing,tails,tail_frames);
}
static void stale(void)
{
    for(unsigned b=1;b<=4;++b) {
        init(); fill(4096); live.spk_primed=1; live.spk_mode=SpkPlaying;
        for(unsigned left=b;left;--left) take_period(&live,left);
        CHECK(audio_ring_fill(&shared.out)==960 && !live.underruns && live.skipped==1);
        init(); fill(4096); live.prime_left=4;
        for(unsigned left=4;left;--left) take_period(&live,left);
        CHECK(audio_ring_fill(&shared.out)==960 && !live.underruns && !live.spk_drift.samples);
    }
}
static void onset(void)
{
    init();
    shared.accepting=0;
    live.cfg.preserve_onset=1;
    int wake=0;
    int16_t silence[2*AUDIO_PERIOD_FRAMES]={0};
    shared.out.head=shared.out.tail=UINT32_MAX-240u;
    spk_arm_onset(&live);
    CHECK(shared.onset_open);
    for (unsigned i=0;i<80u;++i) {
        CHECK(audio_live_play(&shared,silence,240,i*5,&wake)==240 && !wake);
        CHECK(!audio_ring_fill(&shared.out));
    }
    CHECK(audio_live_play(&shared,pcm,240,400,&wake)==240 && wake);
    CHECK(shared.have_pcm && shared.onset_taken==240u);
    CHECK(shared.silence_dropped==19200u && !shared.nonzero_dropped);
    CHECK(audio_live_play(&shared,silence,240,405,&wake)==240 && !wake);
    CHECK(shared.onset_taken==480u && audio_ring_fill(&shared.out)==480u);
    live.onset_lead=1;
    for (unsigned i=0;i<8u;++i) CHECK(audio_ring_write(&shared.out,silence,480)==480);
    CHECK(spk_keep_prefill(&live,4320u)>=4320u);
    take_period(&live,1);
    CHECK(!live.skipped && !live.onset_silence && live.stereo[0]==1000 && live.stereo[1]==-1000);
    take_period(&live,1);
    CHECK(!live.skipped && live.onset_silence==480u && !live.stereo[0]);
    /* A signal on the right channel alone is not silence. */
    fill(5000u);
    for (unsigned i=0;i<960u;++i) out[((shared.out.tail*2u)+i)%(AUDIO_LIVE_RING*2u)]=0;
    out[(shared.out.tail*2u+959u)%(AUDIO_LIVE_RING*2u)]=-2;
    live.onset_lead=1;
    take_period(&live,1);
    CHECK(live.stereo[959]==-2 && live.onset_silence==480u && !live.skipped);
    audio_live_control(&shared,-1,1);
    audio_live_control(&shared,-1,0);
    CHECK(shared.onset_cancelled && spk_keep_prefill(&live,4000u)==AUDIO_LIVE_START_FRAMES);
    CHECK(!live.onset_lead);
    CHECK(audio_live_play(&shared,pcm,240,500,&wake)==240 && shared.nonzero_dropped==240u);
    CHECK(shared.offered==shared.taken+shared.dropped && shared.dropped==shared.nonzero_dropped+shared.silence_dropped);
    audio_live_running(&shared,0,0); audio_live_running(&shared,1,0);
    CHECK(!shared.onset_cancelled && !shared.have_pcm);
    live.ledger_epoch=shared.epoch;
    live.onset_lead=1;
    fill(AUDIO_LIVE_ONSET_LIMIT+1u);
    take_period(&live,1);
    CHECK(!live.onset_lead && live.skipped==1u && live.onset_stale>0u);
    CHECK(audio_ring_fill(&shared.out)==AUDIO_LIVE_TARGET);
    live.mic_only=1; shared.onset_open=0;
    spk_arm_onset(&live);
    CHECK(!shared.onset_open);
    live.mic_only=0; live.sleeping=1;
    spk_arm_onset(&live);
    CHECK(!shared.onset_open);
}
static void resume_onset(void)
{
    /* Hardware ledger after a timed resume. A 23 ms scheduling gap
     * occurred at the third audible refill. Keep every nonzero frame. */
    init(); live.onset_lead=1; live.prime_left=4;
    unsigned levels[]={6720u,6480u,6960u,6960u};
    for (unsigned i=0;i<4;i++) {
        fill(levels[i]); take_period(&live,1);
        CHECK(audio_ring_fill(&shared.out)==levels[i]-480u && !live.skipped && !live.onset_stale);
        CHECK(live.stereo[0]==1000 && live.stereo[959]==-1000);
    }
    /* Reclaim actual zeros without discarding part of a long tone or
     * cutting into the next complete DSP refill and its reserve. */
    memset(out,0,sizeof out);
    int16_t silence[960]={0};
    for (unsigned i=0;i<12 && live.onset_lead;i++) {
        CHECK(audio_ring_write(&shared.out,silence,480)==480);
        take_period(&live,1);
        CHECK(audio_ring_fill(&shared.out)>=AUDIO_LIVE_TARGET && !live.skipped);
    }
    CHECK(!live.onset_lead && live.onset_silence && !live.underruns);
    live.onset_lead=1; fill(AUDIO_LIVE_ONSET_LIMIT+240u);
    take_period(&live,1);
    CHECK(live.onset_stale==AUDIO_LIVE_ONSET_LIMIT+240u-AUDIO_LIVE_TARGET-480u);
}
static void playing_burst(void)
{
    /* On the device a two-completion refill with 3120 frames queued
     * used to skip 1200 frames, then repeat 110 over the next seconds. */
    init();
    live.cfg.preserve_onset=1; live.spk_primed=1; live.spk_mode=SpkPlaying;
    shared.output_frames=240;
    for(unsigned i=0;i<3120;++i) {pcm[2*i]=(int16_t)(i+1); pcm[2*i+1]=(int16_t)(-1-(int)i);}
    fill(3120);
    for(unsigned period=0;period<6;++period) {
        take_period(&live,period==0 ? 2 : 1);
        for(unsigned i=0;i<480;++i) {
            int sample=(int)(480*period+i+1);
            CHECK(live.stereo[2*i]==sample && live.stereo[2*i+1]==-sample);
        }
    }
    CHECK(!live.skipped && !live.underruns && !live.onset_stale && audio_ring_fill(&shared.out)==240);
    CHECK(!live.onset_lead);
    drift_reset(&live.spk_drift);
    for(unsigned i=0;i<480;++i) {
        unsigned level=i==0 ? 1920u : 960u+(i&1u)*240u;
        CHECK(!drift_update(&live.spk_drift,level,1));
    }
    CHECK(live.spk_drift.setpoint/64>=1080 && live.spk_drift.setpoint/64<=1100);
    for(unsigned i=0;i<7;++i) {
        init();
        live.cfg.preserve_onset=1; live.spk_primed=1; live.spk_mode=SpkPlaying;
        shared.output_frames=240;
        if(i==0) shared.muted=1;
        if(i==1) shared.want_out=0;
        if(i==2) ++shared.epoch;
        if(i==3) live.sleeping=1;
        if(i==4) live.spk_ending=1;
        if(i==5) live.aborting=1;
        fill(i==6 ? AUDIO_LIVE_ONSET_LIMIT+240u : 3120u);
        take_period(&live,2);
        CHECK(!live.onset_lead && live.skipped==1u && audio_ring_fill(&shared.out)==1440u);
    }
}
static void stereo_gain(void)
{
    init();
    AudioAmps a = {0};
    live.amps = &a;
    live.prot_active = 1;
    CHECK(live_gain_cap(&live) == FS19XX_GAIN_CAP_PROTECTED);
    a.lower_pair = a.released = a.stereo_daily = a.stock = 1;
    a.configured = a.present = 0xcu;
    a.preset_bytes = AUDIO_PRESET_BYTES;
    a.response[0] = 1; a.response[1] = a.response[2] = 4; a.response[3] = 8;
    for (unsigned i = 2; i < 4; ++i) {
        a.amp[i].devid = FS19XX_DEVID;
        a.amp[i].revid = 0xa3;
        a.amp[i].address = audio_amp_address(i);
    }
    CHECK(live_gain_cap(&live) == FS19XX_GAIN_CAP);
    live.cfg.level = 8;
    CHECK(live_gain_cap(&live) == AUDIO_AMPS_TEST_GAIN);
    live.cfg.level = 10;
    live.prot_active = 0;
    CHECK(live_gain_cap(&live) == FS19XX_GAIN_CAP);
    a.stereo_daily = 0;
    CHECK(live_gain_cap(&live) == AUDIO_AMPS_TEST_GAIN);
    live.amps = NULL;
}
int main(void) {boundaries(); replay(); stale(); onset(); resume_onset(); playing_burst(); stereo_gain(); printf("PASS prime: %u checks\n",checks); return 0;}
