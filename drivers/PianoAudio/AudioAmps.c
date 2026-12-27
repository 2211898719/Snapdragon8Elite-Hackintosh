/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The four amplifiers as a group: see AudioAmps.h. */
#include "AudioAmps.h"
#include "AudioSha256.h"

static const uint8_t kAddress[AUDIO_AMPS] = AUDIO_AMP_ADDRESSES;
static const char *const kName[AUDIO_AMPS] = {"Top Left", "Top Right", "Bottom Left", "Bottom Right"};

const char *audio_amp_name(unsigned slot) {return slot < AUDIO_AMPS ? kName[slot] : "?";}
uint8_t audio_amp_address(unsigned slot) {return slot < AUDIO_AMPS ? kAddress[slot] : 0;}

static void sleep_ms(AudioAmps *g, uint32_t ms) {if (g->io.bus->sleep_us) g->io.bus->sleep_us(g->io.bus->context, ms * 1000u);}
static void done(AudioAmps *g) {if (g->io.done) g->io.done(g->io.owner);}
static int reset_line(AudioAmps *g, unsigned slot, int release)
{
    const int r = g->io.reset ? g->io.reset(g->io.owner, slot, release) : -1;
    if (r) g->reset_errors++;
    return r;
}

static void hold_reset(AudioAmps *g)
{
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) reset_line(g, s, 0);
    g->released = 0;
    g->lower_pair = 0;
    g->stereo_daily = 0;
    g->present = g->configured = g->started = 0;
}

void audio_amps_init(AudioAmps *g, const AudioAmpsIo *io)
{
    for (unsigned i = 0; i < sizeof *g; ++i) ((uint8_t *)g)[i] = 0;
    g->io = *io;
    g->preset = AudioPresetMissing;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        fs19xx_init_amp(&g->amp[s], g->io.bus, kAddress[s]);
        g->probe[s] = g->find[s] = g->config[s] = 1;   /* not tried */
    }
}

int audio_preset_check(const uint8_t *data, uint32_t size, int any, int *fsm_error, int *stock)
{
    int st = 0, fe = FsmOk;
    int r = AudioPresetOk;
    if (!data || !size) r = AudioPresetMissing;
    else if (size > AUDIO_PRESET_MAX_BYTES) r = AudioPresetTooBig;
    else {
        st = audio_preset_is_stock(data, size);
        fe = fsm_check(data, size, 0);
        if (fe != FsmOk) r = AudioPresetBadContainer;
        else if (!st && !any) r = AudioPresetNotStock;
    }
    if (fsm_error) *fsm_error = fe;
    if (stock) *stock = st;
    return r;
}

const char *audio_preset_error(int error)
{
    switch (error) {
    case AudioPresetOk: return "ok";
    case AudioPresetMissing: return "no preset";
    case AudioPresetTooBig: return "larger than 64 KiB";
    case AudioPresetNotStock: return "not the stock fs19xx.fsm (size or SHA-256 differ; piano-audio-preset-any=1 takes it)";
    case AudioPresetBadContainer: return "not a valid fs19xx.fsm container";
    default: return "?";
    }
}

const char *audio_amps_error(int error)
{
    switch (error) {
    case AudioAmpsOk: return "ok";
    case AudioAmpsErrMissing: return "not all four amplifiers answered";
    case AudioAmpsErrPreset: return "the preset was refused";
    case AudioAmpsErrBlock: return "the preset has no usable block for an amplifier";
    case AudioAmpsErrConfigure: return "configuring an amplifier failed";
    case AudioAmpsErrState: return "the amplifiers are not in the state this needs";
    case AudioAmpsErrStart: return "starting an amplifier failed";
    case AudioAmpsErrBus: return "a bus error";
    default: return "?";
    }
}

unsigned audio_amps_probe(AudioAmps *g)
{
    g->lower_pair = 0;
    g->stereo_daily = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) reset_line(g, s, 0);
    sleep_ms(g, 10);
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) reset_line(g, s, 1);
    g->released = 1;
    sleep_ms(g, 5);
    g->present = g->configured = g->started = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        fs19xx_init_amp(&g->amp[s], g->io.bus, kAddress[s]);
        g->probe[s] = fs19xx_probe(&g->amp[s]);
        if (!g->probe[s]) g->present |= 1u << s;
    }
    /* Only retry an unresponsive amplifier if a sibling established the
     * bus orientation. End the burst before cycling just its reset line.
     * Do not touch a foreign device or replay configuration writes. */
    if (g->present && !g->reset_errors) {
        for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
            if (g->probe[s] != Fs19xxErrTimeout) continue;
            done(g);
            if (reset_line(g, s, 0)) break;
            sleep_ms(g, 20);
            if (reset_line(g, s, 1)) break;
            sleep_ms(g, 15);
            fs19xx_init_amp(&g->amp[s], g->io.bus, kAddress[s]);
            g->probe[s] = fs19xx_probe(&g->amp[s]);
            if (!g->probe[s]) g->present |= 1u << s;
        }
    }
    done(g);
    return g->present;
}

static int known_amp(const Fs19xx *a)
{
    return a->devid == FS19XX_DEVID && a->revid == 0xa3;
}

/* Settle one pad at a time. The four addresses are the only ones on
 * this board's amplifier bus. Never use a general address scan. */
static int release_probe(AudioAmps *g, unsigned slot)
{
    if (reset_line(g, slot, 1)) return -1;
    g->released = 1;
    sleep_ms(g, 25);
    fs19xx_init_amp(&g->amp[slot], g->io.bus, kAddress[slot]);
    g->probe[slot] = fs19xx_probe(&g->amp[slot]);
    done(g);
    if (g->probe[slot] == Fs19xxErrTimeout) return 0;
    if (g->probe[slot] || !known_amp(&g->amp[slot])) return -1;
    g->present |= 1u << slot;
    return 1;
}

static int quiet_in_reset(AudioAmps *g, unsigned mask)
{
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        if (!(mask & (1u << s))) continue;
        Fs19xx probe;
        uint16_t id = 0;
        fs19xx_init_amp(&probe, g->io.bus, kAddress[s]);
        const int r = fs19xx_read(&probe, FS19XX_REG_DEVID, &id);
        done(g);
        if (!r) return 0;   /* unexpected response, possibly an address collision */
    }
    return 1;
}

/* Measure each reset line independently. Some boards acknowledge 0x34
 * when only the reset labelled 0x37 is released. Never send even a soft
 * reset to an address with two possible listeners. Only examine DEVID
 * and REVID on the four documented FS19xx addresses. */
static int reset_response(AudioAmps *g, unsigned line)
{
    if (reset_line(g, line, 1)) return -1;
    sleep_ms(g, 30);
    unsigned observed = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        Fs19xx probe;
        uint16_t id = 0;
        fs19xx_init_amp(&probe, g->io.bus, kAddress[s]);
        if (fs19xx_read(&probe, FS19XX_REG_DEVID, &id)) continue;
        observed |= 1u << s;
        g->response[line] = observed;
        if (id != FS19XX_DEVID || fs19xx_probe(&probe) || !known_amp(&probe)) {
            done(g);
            return -1;
        }
    }
    done(g);
    g->response[line] = observed;
    if (reset_line(g, line, 0)) return -1;
    sleep_ms(g, 15);
    return quiet_in_reset(g, 0xfu) ? 0 : -1;
}

unsigned audio_amps_recover_stereo(AudioAmps *g)
{
    if (g->configured || g->started || !g->released) return 0;
    const int top_right = (g->present == 0xdu && g->probe[1] == Fs19xxErrTimeout) ||
                          (g->present == 0xfu && !g->probe[1] && known_amp(&g->amp[1]));
    if (!top_right || g->reset_errors || !g->io.bus || !g->io.bus->sleep_us ||
        !known_amp(&g->amp[0]) || !known_amp(&g->amp[2]) || !known_amp(&g->amp[3])) goto fail;
    hold_reset(g);
    sleep_ms(g, 30);
    if (g->reset_errors || !quiet_in_reset(g, 0xfu)) goto fail;
    for (unsigned i = 0; i < AUDIO_AMPS; ++i)
        if (reset_response(g, i)) goto fail;

    /* The upper right can temporarily respond at 0x37 and disappear
     * during configuration, even if all four IDs were initially correct.
     * In recovery mode never release it alongside the lower left at
     * 0x34. No upper device receives a preset, gain or power write. */
    if (g->response[0] != 1u || g->response[2] != 4u || g->response[3] != 8u) goto fail;
    if (g->response[1] != 0u && g->response[1] != 2u && g->response[1] != 4u) goto fail;
    if (release_probe(g, 2) != 1 || !quiet_in_reset(g, 0xbu) ||
        release_probe(g, 3) != 1 || !quiet_in_reset(g, 3u)) goto fail;
    g->lower_pair = 1;
    return g->present;
fail:
    hold_reset(g);
    return 0;
}

static int group_ready(const AudioAmps *g)
{
    return !g->reset_errors && g->released && g->present == audio_amps_mask(g) &&
           g->configured == g->present;
}

unsigned audio_amps_stereo_cap(const AudioAmps *g)
{
    /* The upper right and lower left both answered at 0x34 in the isolated
     * reset sweep. Hold both upper pads low and use only the two checked
     * lower slots. The four-channel protected graph is never available here. */
    if (!g->lower_pair || !g->stereo_daily || !group_ready(g) || g->off_errors ||
        g->preset != AudioPresetOk || !g->stock || g->preset_bytes != AUDIO_PRESET_BYTES ||
        g->response[0] != 1 || g->response[1] != 4 || g->response[2] != 4 || g->response[3] != 8)
        return AUDIO_AMPS_TEST_GAIN;
    for (unsigned i = 2; i < AUDIO_AMPS; ++i) {
        const Fs19xx *a = &g->amp[i];
        if (!known_amp(a) || a->address != kAddress[i] || g->probe[i] || g->find[i] || g->config[i] ||
            a->skipped || a->waits_missed || a->bus_errors)
            return AUDIO_AMPS_TEST_GAIN;
    }
    return FS19XX_GAIN_CAP;
}

int audio_amps_configure(AudioAmps *g, const uint8_t *preset, uint32_t size, int any)
{
    g->preset_bytes = size;
    g->preset = audio_preset_check(preset, size, any, &g->preset_fsm, &g->stock);
    int r = AudioAmpsOk;
    if (g->reset_errors || g->present != audio_amps_mask(g)) r = AudioAmpsErrMissing;
    else if (g->preset != AudioPresetOk) r = AudioAmpsErrPreset;
    Fs19xxPreset blocks[AUDIO_AMPS];
    for (unsigned s = 0; !r && s < AUDIO_AMPS; ++s) {
        if (!(g->present & (1u << s))) continue;
        g->find[s] = fsm_find(preset, size, kAddress[s], g->amp[s].devid, &blocks[s]);
        if (g->find[s] != FsmOk) r = AudioAmpsErrBlock;
    }
    for (unsigned s = 0; !r && s < AUDIO_AMPS; ++s) {
        if (!(g->present & (1u << s))) continue;
        g->config[s] = fs19xx_configure(&g->amp[s], &blocks[s]);
        if (g->config[s]) r = AudioAmpsErrConfigure;
        else g->configured |= 1u << s;
    }
    done(g);
    if (r) audio_amps_hold(g);
    return r;
}

unsigned audio_amps_read(AudioAmps *g)
{
    unsigned failed = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        if (!(g->present >> s & 1u)) {g->status[s].ok = 0; continue;}
        if (fs19xx_read_status(&g->amp[s], &g->status[s])) failed |= 1u << s;
    }
    if (g->started && !g->have_first && !failed) {
        for (unsigned s = 0; s < AUDIO_AMPS; ++s) g->first[s] = g->status[s];
        g->have_first = 1;
    }
    done(g);
    return failed;
}

int audio_amps_poll(AudioAmps *g, AudioAmpsPoll *p)
{
    if (p->failed || p->next >= AUDIO_AMPS * FS19XX_STATUS_FIELDS) return -1;
    if (g->lower_pair && !p->next) p->next = 2u * FS19XX_STATUS_FIELDS;
    const unsigned slot = p->next / FS19XX_STATUS_FIELDS;
    const unsigned field = p->next % FS19XX_STATUS_FIELDS;
    if (!(g->present >> slot & 1u) || fs19xx_read_status_field(&g->amp[slot], &p->status[slot], field)) {
        p->failed |= 1u << slot;
        done(g);
        return -1;
    }
    done(g);
    if (++p->next != AUDIO_AMPS * FS19XX_STATUS_FIELDS) return 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s) {
        if (!(g->present & (1u << s))) continue;
        p->status[s].ok = 1;
        g->status[s] = p->status[s];
        if (g->started && !g->have_first) g->first[s] = p->status[s];
    }
    if (g->started) g->have_first = 1;
    return 1;
}

int audio_amps_all_down(const AudioAmps *g)
{
    if (!g->configured) return 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s)
        if ((g->configured >> s & 1u) && !fs19xx_status_down(&g->status[s])) return 0;
    return 1;
}

int audio_amps_start(AudioAmps *g, unsigned gain) {return audio_amps_start_capped(g, gain, AUDIO_AMPS_TEST_GAIN);}

int audio_amps_start_capped(AudioAmps *g, unsigned gain, unsigned cap)
{
    if (!group_ready(g) || g->started) return AudioAmpsErrState;
    if (g->lower_pair) {
        if (reset_line(g, 0, 0) || reset_line(g, 1, 0)) {audio_amps_hold(g); return AudioAmpsErrState;}
        const unsigned limit = audio_amps_stereo_cap(g);
        if (cap > limit) cap = limit;
    }
    if (cap > FS19XX_GAIN_HARD_LIMIT) cap = FS19XX_GAIN_HARD_LIMIT;
    if (gain > cap) gain = cap;
    g->have_first = 0;
    int r = AudioAmpsOk;
    for (unsigned s = 0; !r && s < AUDIO_AMPS; ++s) {
        if (!(g->configured & (1u << s))) continue;
        if (fs19xx_start(&g->amp[s], 48000, 6144000, gain, 1)) r = AudioAmpsErrStart;
        else g->started |= 1u << s;
    }
    done(g);
    if (r) {audio_amps_off(g); return r;}
    return AudioAmpsOk;
}

int audio_amps_gain_slot(AudioAmps *g, unsigned slot, unsigned gain, unsigned cap)
{
    if (slot >= AUDIO_AMPS || !group_ready(g) || g->started != g->configured || !(g->started & (1u << slot))) return AudioAmpsErrState;
    if (g->lower_pair) {
        const unsigned limit = audio_amps_stereo_cap(g);
        if (cap > limit) cap = limit;
    }
    if (cap > FS19XX_GAIN_HARD_LIMIT) cap = FS19XX_GAIN_HARD_LIMIT;
    if (gain > cap) gain = cap;
    const int r = fs19xx_write(&g->amp[slot], FS19XX_REG_VOLCTRL, (uint16_t)(gain << 8 | 0x00c0u));
    done(g);
    if (r) {audio_amps_off(g); return AudioAmpsErrBus;}
    g->amp[slot].gain = (uint8_t)gain;
    return AudioAmpsOk;
}

int audio_amps_unmute(AudioAmps *g)
{
    if (!group_ready(g) || g->started != g->configured) return AudioAmpsErrState;
    int r = AudioAmpsOk;
    for (unsigned s = 0; !r && s < AUDIO_AMPS; ++s)
        if ((g->started & (1u << s)) && fs19xx_mute(&g->amp[s], 0)) r = AudioAmpsErrBus;
    g->have_first = 0;   /* the first reading of the stream: after this */
    done(g);
    if (r) audio_amps_off(g);
    return r;
}

unsigned audio_amps_mute(AudioAmps *g)
{
    unsigned bad = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s)
        if ((g->started >> s & 1u) && fs19xx_mute(&g->amp[s], 1)) bad |= 1u << s;
    g->have_first = 0;
    done(g);
    return bad;
}

unsigned audio_amps_check(AudioAmps *g)
{
    if (!g->started) return 0;
    if (!group_ready(g) || g->started != g->configured) return audio_amps_mask(g);
    if (g->lower_pair) {
        unsigned bad = fs19xx_group_check(g->status + 2, g->have_first ? g->first + 2 : 0, 2) << 2;
        const unsigned limit = audio_amps_stereo_cap(g);
        for (unsigned i = 2; i < AUDIO_AMPS; ++i) {
            const unsigned gain = g->status[i].volctrl >> 8;
            if (gain > limit || gain != g->amp[i].gain) bad |= 1u << i;
        }
        return bad;
    }
    return fs19xx_group_check(g->status, g->have_first ? g->first : 0, AUDIO_AMPS);
}

unsigned audio_amps_off(AudioAmps *g)
{
    unsigned bad = 0;
    for (unsigned s = 0; s < AUDIO_AMPS; ++s)   /* every DAC muted first, then each powered down (35 ms each) */
        if (g->present >> s & 1u) (void)fs19xx_mute(&g->amp[s], 1);
    for (unsigned s = 0; s < AUDIO_AMPS; ++s)
        if ((g->present >> s & 1u) && fs19xx_shutdown(&g->amp[s])) bad |= 1u << s;
    if (bad) {
        g->off_errors++;
        /* A NACK can leave an amp powered. Assert hardware reset before
         * callers tear down the DSP graph and its clock. */
        hold_reset(g);
    }
    g->started = 0;
    g->have_first = 0;
    done(g);
    return bad;
}

void audio_amps_hold(AudioAmps *g)
{
    if ((g->configured || g->started) && audio_amps_off(g)) return;   /* already held in reset */
    hold_reset(g);
    done(g);
}
