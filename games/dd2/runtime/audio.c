// DirectSound 7 software audio mixer for DD2.
// Implements IDirectSound, IDirectSoundBuffer, and IDirectSoundNotify COM vtables
// backed by a thread-safe host PCM mixer that Android (miniaudio) or host tests pull from.
#include "startup.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum {
    DS_OBJECT = 0x7b000,
    DS_TABLE = 0x7b100,
    DSB_TABLE = 0x7b200,
    DSN_TABLE = 0x7b300,
    DSB_OBJECTS = 0x7b400,
    DSN_OBJECTS = 0x7b500,
    DS_METHODS = 0x30005000,
    DSB_METHODS = 0x30006000,
    DSN_METHODS = 0x30007000,
    AUDIO_PCM_BASE = 0x0f000000,
    AUDIO_PCM_LIMIT = 0x0ff00000,
    DD2_MAX_AUDIO_BUFFERS = 64
};

typedef struct {
    bool active;
    bool is_primary;
    bool playing;
    bool looping;
    uint32_t refs;
    uint32_t guest_addr;
    uint32_t capacity;
    uint32_t size;
    uint8_t* host_pcm;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample;
    uint32_t block_align;
    double play_frame;
    int32_t volume_mb;
    int32_t pan_mb;
    float gain;
    float pan_l;
    float pan_r;
} AudioBuffer;

typedef struct DD2AudioState {
    pthread_mutex_t lock;
    bool initialized;
    bool paused;
    bool muted;
    uint32_t pcm_next;
    uint32_t buffer_count;
    AudioBuffer buffers[DD2_MAX_AUDIO_BUFFERS];
} DD2AudioState;

static void init_com_object(uint8_t* mem, uint32_t address, uint32_t table, uint32_t methods, uint32_t count) {
    mem_wr32(mem, address, table);
    for (uint32_t i = 0; i < count; i++)
        mem_wr32(mem, table + 4 * i, methods + 4 * i);
}

static float mb_to_gain(int32_t mb) {
    if (mb <= -10000)
        return 0.0f;
    if (mb >= 0)
        return 1.0f;
    return powf(10.0f, (float)mb / 2000.0f);
}

static void update_pan(AudioBuffer* b) {
    if (b->pan_mb == 0) {
        b->pan_l = 1.0f;
        b->pan_r = 1.0f;
    } else if (b->pan_mb < 0) {
        b->pan_l = 1.0f;
        b->pan_r = mb_to_gain(b->pan_mb);
    } else {
        b->pan_l = mb_to_gain(-b->pan_mb);
        b->pan_r = 1.0f;
    }
}

static DD2AudioState* ensure_audio(DD2Process* process) {
    DD2AudioState* st = (DD2AudioState*)process->audio_state;
    if (!st) {
        st = (DD2AudioState*)calloc(1, sizeof(DD2AudioState));
        if (!st)
            return NULL;
        pthread_mutex_init(&st->lock, NULL);
        st->initialized = true;
        st->pcm_next = AUDIO_PCM_BASE;
        process->audio_state = st;
    }
    return st;
}

void dd2_audio_destroy(DD2Process* process) {
    DD2AudioState* st = (DD2AudioState*)process->audio_state;
    if (!st)
        return;
    pthread_mutex_lock(&st->lock);
    for (uint32_t i = 0; i < st->buffer_count; i++) {
        free(st->buffers[i].host_pcm);
        st->buffers[i].host_pcm = NULL;
        st->buffers[i].active = false;
        st->buffers[i].playing = false;
    }
    pthread_mutex_unlock(&st->lock);
    pthread_mutex_destroy(&st->lock);
    free(st);
    process->audio_state = NULL;
}

void dd2_audio_set_paused(DD2Process* process, bool paused) {
    DD2AudioState* st = (DD2AudioState*)process->audio_state;
    if (!st)
        return;
    pthread_mutex_lock(&st->lock);
    st->paused = paused;
    pthread_mutex_unlock(&st->lock);
}

void dd2_audio_set_muted(DD2Process* process, bool muted) {
    DD2AudioState* st = (DD2AudioState*)process->audio_state;
    if (!st)
        return;
    pthread_mutex_lock(&st->lock);
    st->muted = muted;
    pthread_mutex_unlock(&st->lock);
}

void dd2_audio_create(DD2Process* process) {
    CpuContext* cpu = &process->cpu;
    uint32_t out_ptr = arg(cpu, 1);
    if (!process->audio_enabled) {
        if (out_ptr)
            mem_wr32(cpu->mem, out_ptr, 0);
        finish(cpu, 3, 0x88780078u); // DSERR_NODRIVER
        return;
    }
    DD2AudioState* st = ensure_audio(process);
    if (!st) {
        if (out_ptr)
            mem_wr32(cpu->mem, out_ptr, 0);
        finish(cpu, 3, 0x8007000eu); // E_OUTOFMEMORY
        return;
    }
    init_com_object(cpu->mem, DS_OBJECT, DS_TABLE, DS_METHODS, 16);
    if (out_ptr)
        mem_wr32(cpu->mem, out_ptr, DS_OBJECT);
    finish(cpu, 3, 0); // DS_OK
}

static AudioBuffer* lookup_buffer(DD2AudioState* st, uint32_t obj_addr) {
    if (obj_addr < DSB_OBJECTS || ((obj_addr - DSB_OBJECTS) & 3u))
        return NULL;
    uint32_t idx = (obj_addr - DSB_OBJECTS) / 4u;
    if (idx >= st->buffer_count)
        return NULL;
    return &st->buffers[idx];
}

static void ds_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    DD2AudioState* st = ensure_audio(process);
    switch (method) {
    case 0: // QueryInterface
        finish(cpu, 3, 0x80004002u);
        break;
    case 1: // AddRef
        finish(cpu, 1, 1);
        break;
    case 2: // Release
        finish(cpu, 1, 0);
        break;
    case 3: { // CreateSoundBuffer(this, lpcDSBufferDesc, ppDSBuffer, pUnkOuter)
        uint32_t desc = arg(cpu, 1);
        uint32_t out_pp = arg(cpu, 2);
        uint32_t flags = mem_rd32(mem, desc + 4);
        uint32_t bytes = mem_rd32(mem, desc + 8);
        uint32_t wfx = mem_rd32(mem, desc + 16);
        bool is_primary = (flags & 1u) != 0;

        uint32_t channels = 2, sample_rate = 44100, bits = 16, block_align = 4;
        if (wfx) {
            channels = mem_rd16(mem, wfx + 2);
            sample_rate = mem_rd32(mem, wfx + 4);
            block_align = mem_rd16(mem, wfx + 12);
            bits = mem_rd16(mem, wfx + 14);
            if (!channels)
                channels = 2;
            if (!sample_rate)
                sample_rate = 44100;
            if (!bits)
                bits = 16;
            if (!block_align)
                block_align = channels * (bits / 8u);
        }

        pthread_mutex_lock(&st->lock);
        uint32_t chosen = DD2_MAX_AUDIO_BUFFERS;
        if (!is_primary) {
            // Prefer reusing an inactive slot whose guest PCM region already fits.
            for (uint32_t i = 0; i < st->buffer_count; i++) {
                AudioBuffer* b = &st->buffers[i];
                if (!b->active && !b->is_primary && b->capacity >= bytes) {
                    chosen = i;
                    break;
                }
            }
        }
        if (chosen == DD2_MAX_AUDIO_BUFFERS) {
            // Try any inactive empty slot or allocate a new one.
            for (uint32_t i = 0; i < st->buffer_count; i++) {
                if (!st->buffers[i].active && st->buffers[i].capacity == 0) {
                    chosen = i;
                    break;
                }
            }
            if (chosen == DD2_MAX_AUDIO_BUFFERS) {
                if (st->buffer_count >= DD2_MAX_AUDIO_BUFFERS) {
                    pthread_mutex_unlock(&st->lock);
                    finish(cpu, 4, 0x8007000eu);
                    return;
                }
                chosen = st->buffer_count++;
            }
        }

        AudioBuffer* b = &st->buffers[chosen];
        if (!is_primary) {
            uint32_t aligned = (bytes + 15u) & ~15u;
            if (aligned < 64u)
                aligned = 64u;
            if (b->capacity < bytes) {
                if (aligned > AUDIO_PCM_LIMIT - st->pcm_next) {
                    pthread_mutex_unlock(&st->lock);
                    finish(cpu, 4, 0x8007000eu);
                    return;
                }
                b->guest_addr = st->pcm_next;
                b->capacity = aligned;
                st->pcm_next += aligned;
                free(b->host_pcm);
                b->host_pcm = (uint8_t*)calloc(1, aligned);
            }
            if (!b->host_pcm) {
                pthread_mutex_unlock(&st->lock);
                finish(cpu, 4, 0x8007000eu);
                return;
            }
            memset(mem + b->guest_addr, 0, bytes);
            memset(b->host_pcm, 0, bytes);
        }
        b->active = true;
        b->is_primary = is_primary;
        b->playing = false;
        b->looping = false;
        b->refs = 1;
        b->size = bytes;
        b->sample_rate = sample_rate;
        b->channels = channels;
        b->bits_per_sample = bits;
        b->block_align = block_align;
        b->play_frame = 0.0;
        b->volume_mb = 0;
        b->pan_mb = 0;
        b->gain = 1.0f;
        b->pan_l = 1.0f;
        b->pan_r = 1.0f;
        pthread_mutex_unlock(&st->lock);

        uint32_t obj_addr = DSB_OBJECTS + 4u * chosen;
        init_com_object(mem, obj_addr, DSB_TABLE, DSB_METHODS, 24);
        if (out_pp)
            mem_wr32(mem, out_pp, obj_addr);
        finish(cpu, 4, 0);
        break;
    }
    case 4: { // GetCaps(this, lpDSCaps)
        uint32_t dst = arg(cpu, 1);
        if (dst) {
            uint32_t sz = mem_rd32(mem, dst);
            if (sz >= 4 && sz <= 128)
                memset(mem + dst + 4, 0, sz - 4);
            if (sz >= 96) {
                mem_wr32(mem, dst + 4, 0x00000fffu); // DSCAPS flags
                mem_wr32(mem, dst + 8, 8000u);
                mem_wr32(mem, dst + 12, 48000u);
                mem_wr32(mem, dst + 16, 1u);
                mem_wr32(mem, dst + 20, 32u);
                mem_wr32(mem, dst + 24, 32u);
                mem_wr32(mem, dst + 28, 32u);
            }
        }
        finish(cpu, 2, 0);
        break;
    }
    case 6: // SetCooperativeLevel(this, hwnd, dwLevel)
        finish(cpu, 3, 0);
        break;
    case 7: // Compact
        finish(cpu, 1, 0);
        break;
    default:
        recomp_unimplemented(cpu, DS_METHODS + 4 * method, "IDirectSound method");
    }
}

static void dsb_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    DD2AudioState* st = ensure_audio(process);
    uint32_t obj = arg(cpu, 0);
    AudioBuffer* b = lookup_buffer(st, obj);
    if (!b)
        recomp_unimplemented(cpu, obj, "invalid IDirectSoundBuffer");

    switch (method) {
    case 0: { // QueryInterface(this, riid, ppvObj) -> IDirectSoundNotify
        uint32_t idx = (obj - DSB_OBJECTS) / 4u;
        uint32_t notify_addr = DSN_OBJECTS + 4u * idx;
        init_com_object(mem, notify_addr, DSN_TABLE, DSN_METHODS, 8);
        if (arg(cpu, 2))
            mem_wr32(mem, arg(cpu, 2), notify_addr);
        finish(cpu, 3, 0);
        break;
    }
    case 1: // AddRef
        finish(cpu, 1, ++b->refs);
        break;
    case 2: { // Release
        pthread_mutex_lock(&st->lock);
        uint32_t refs = b->refs ? --b->refs : 0;
        if (refs == 0) {
            b->playing = false;
            b->looping = false;
            b->active = false;
        }
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 1, refs);
        break;
    }
    case 3: { // GetCaps(this, lpDSBCaps)
        uint32_t dst = arg(cpu, 1);
        if (dst) {
            uint32_t sz = mem_rd32(mem, dst);
            if (sz >= 20) {
                memset(mem + dst + 4, 0, sz - 4);
                mem_wr32(mem, dst + 4, b->is_primary ? 1u : 0x18180u);
                mem_wr32(mem, dst + 8, b->size);
            }
        }
        finish(cpu, 2, 0);
        break;
    }
    case 4: { // GetCurrentPosition(this, lpdwPlay, lpdwWrite)
        uint32_t out_play = arg(cpu, 1), out_write = arg(cpu, 2);
        uint32_t pos = 0;
        pthread_mutex_lock(&st->lock);
        if (b->size && b->block_align) {
            uint32_t total_frames = b->size / b->block_align;
            uint32_t frame = total_frames ? ((uint32_t)b->play_frame % total_frames) : 0;
            pos = frame * b->block_align;
        }
        pthread_mutex_unlock(&st->lock);
        if (out_play)
            mem_wr32(mem, out_play, pos);
        if (out_write)
            mem_wr32(mem, out_write, pos);
        finish(cpu, 3, 0);
        break;
    }
    case 6: // GetVolume
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), (uint32_t)b->volume_mb);
        finish(cpu, 2, 0);
        break;
    case 7: // GetPan
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), (uint32_t)b->pan_mb);
        finish(cpu, 2, 0);
        break;
    case 8: // GetFrequency
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), b->sample_rate);
        finish(cpu, 2, 0);
        break;
    case 9: { // GetStatus(this, lpdwStatus)
        uint32_t status = 0;
        pthread_mutex_lock(&st->lock);
        if (b->playing)
            status = 1u | (b->looping ? 4u : 0u);
        pthread_mutex_unlock(&st->lock);
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), status);
        finish(cpu, 2, 0);
        break;
    }
    case 10: // Initialize
        finish(cpu, 3, 0);
        break;
    case 11: { // Lock(this, dwOffset, dwBytes, ppvAudio1, pdwBytes1, ppvAudio2, pdwBytes2, dwFlags)
        uint32_t offset = arg(cpu, 1);
        uint32_t bytes = arg(cpu, 2);
        uint32_t pp1 = arg(cpu, 3), pb1 = arg(cpu, 4);
        uint32_t pp2 = arg(cpu, 5), pb2 = arg(cpu, 6);
        uint32_t flags = arg(cpu, 7);
        if (flags & 2u) { // DSBLOCK_ENTIREBUFFER
            offset = 0;
            bytes = b->size;
        }
        if (b->size == 0) {
            finish(cpu, 8, 0x80070057u);
            return;
        }
        offset %= b->size;
        if (bytes > b->size)
            bytes = b->size;
        uint32_t part1 = (offset + bytes <= b->size) ? bytes : (b->size - offset);
        uint32_t part2 = bytes - part1;
        if (pp1)
            mem_wr32(mem, pp1, b->guest_addr + offset);
        if (pb1)
            mem_wr32(mem, pb1, part1);
        if (pp2)
            mem_wr32(mem, pp2, part2 ? b->guest_addr : 0);
        if (pb2)
            mem_wr32(mem, pb2, part2);
        finish(cpu, 8, 0);
        break;
    }
    case 12: { // Play(this, dwReserved, dwPriority, dwFlags)
        uint32_t flags = arg(cpu, 3);
        pthread_mutex_lock(&st->lock);
        b->playing = true;
        b->looping = (flags & 1u) != 0;
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 4, 0);
        break;
    }
    case 13: { // SetCurrentPosition(this, dwNewPos)
        uint32_t pos = arg(cpu, 1);
        pthread_mutex_lock(&st->lock);
        if (b->size && b->block_align)
            b->play_frame = (double)((pos % b->size) / b->block_align);
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 2, 0);
        break;
    }
    case 14: { // SetFormat(this, lpcfxFormat)
        uint32_t wfx = arg(cpu, 1);
        if (wfx) {
            pthread_mutex_lock(&st->lock);
            b->channels = mem_rd16(mem, wfx + 2);
            b->sample_rate = mem_rd32(mem, wfx + 4);
            b->block_align = mem_rd16(mem, wfx + 12);
            b->bits_per_sample = mem_rd16(mem, wfx + 14);
            pthread_mutex_unlock(&st->lock);
        }
        finish(cpu, 2, 0);
        break;
    }
    case 15: { // SetVolume(this, lVolume)
        int32_t vol = (int32_t)arg(cpu, 1);
        if (vol < -10000)
            vol = -10000;
        if (vol > 0)
            vol = 0;
        pthread_mutex_lock(&st->lock);
        b->volume_mb = vol;
        b->gain = mb_to_gain(vol);
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 2, 0);
        break;
    }
    case 16: { // SetPan(this, lPan)
        int32_t pan = (int32_t)arg(cpu, 1);
        if (pan < -10000)
            pan = -10000;
        if (pan > 10000)
            pan = 10000;
        pthread_mutex_lock(&st->lock);
        b->pan_mb = pan;
        update_pan(b);
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 2, 0);
        break;
    }
    case 17: { // SetFrequency(this, dwFreq)
        uint32_t freq = arg(cpu, 1);
        if (freq) {
            pthread_mutex_lock(&st->lock);
            b->sample_rate = freq;
            pthread_mutex_unlock(&st->lock);
        }
        finish(cpu, 2, 0);
        break;
    }
    case 18: // Stop(this)
        pthread_mutex_lock(&st->lock);
        b->playing = false;
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 1, 0);
        break;
    case 19: { // Unlock(this, pvAudio1, dwBytes1, pvAudio2, dwBytes2)
        uint32_t p1 = arg(cpu, 1), n1 = arg(cpu, 2);
        uint32_t p2 = arg(cpu, 3), n2 = arg(cpu, 4);
        pthread_mutex_lock(&st->lock);
        if (b->host_pcm && b->size) {
            if (p1 && n1 && p1 >= b->guest_addr && p1 - b->guest_addr <= b->size &&
                n1 <= b->size - (p1 - b->guest_addr))
                memcpy(b->host_pcm + (p1 - b->guest_addr), mem + p1, n1);
            if (p2 && n2 && p2 >= b->guest_addr && p2 - b->guest_addr <= b->size &&
                n2 <= b->size - (p2 - b->guest_addr))
                memcpy(b->host_pcm + (p2 - b->guest_addr), mem + p2, n2);
        }
        pthread_mutex_unlock(&st->lock);
        finish(cpu, 5, 0);
        break;
    }
    case 20: // Restore(this)
        finish(cpu, 1, 0);
        break;
    default:
        recomp_unimplemented(cpu, DSB_METHODS + 4 * method, "IDirectSoundBuffer method");
    }
}

static void dsn_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    switch (method) {
    case 0: // QueryInterface
        finish(cpu, 3, 0x80004002u);
        break;
    case 1: // AddRef
        finish(cpu, 1, 1);
        break;
    case 2: // Release
        finish(cpu, 1, 0);
        break;
    case 3: // SetNotificationPositions(this, dwPositionNotifies, pcPositionNotifies)
        finish(cpu, 3, 0);
        break;
    default:
        recomp_unimplemented(cpu, DSN_METHODS + 4 * method, "IDirectSoundNotify method");
    }
}

bool dd2_audio_dispatch(DD2Process* process, uint32_t va) {
    if (va - DS_METHODS < 256u && !(va & 3u)) {
        ds_method(process, (va - DS_METHODS) / 4u);
        return true;
    }
    if (va - DSB_METHODS < 256u && !(va & 3u)) {
        dsb_method(process, (va - DSB_METHODS) / 4u);
        return true;
    }
    if (va - DSN_METHODS < 256u && !(va & 3u)) {
        dsn_method(process, (va - DSN_METHODS) / 4u);
        return true;
    }
    return false;
}

static inline void read_sample_lr(const AudioBuffer* b, uint32_t frame, float* out_l, float* out_r) {
    const uint8_t* ptr = b->host_pcm + frame * b->block_align;
    if (b->bits_per_sample == 16) {
        int16_t l = (int16_t)(ptr[0] | (ptr[1] << 8));
        int16_t r = (b->channels >= 2) ? (int16_t)(ptr[2] | (ptr[3] << 8)) : l;
        *out_l = (float)l;
        *out_r = (float)r;
    } else if (b->bits_per_sample == 8) {
        float l = ((float)ptr[0] - 128.0f) * 256.0f;
        float r = (b->channels >= 2) ? (((float)ptr[1] - 128.0f) * 256.0f) : l;
        *out_l = l;
        *out_r = r;
    } else {
        *out_l = 0.0f;
        *out_r = 0.0f;
    }
}

void dd2_audio_mix(DD2Process* process, int16_t* out_stereo, uint32_t frame_count, uint32_t out_sample_rate) {
    if (!out_stereo || !frame_count)
        return;
    memset(out_stereo, 0, (size_t)frame_count * 2u * sizeof(int16_t));
    DD2AudioState* st = (DD2AudioState*)process->audio_state;
    if (!st || !out_sample_rate)
        return;

    float stack_mix[2048];
    float* mix = (frame_count * 2u <= 2048u) ? stack_mix : (float*)malloc((size_t)frame_count * 2u * sizeof(float));
    if (!mix)
        return;
    memset(mix, 0, (size_t)frame_count * 2u * sizeof(float));

    bool muted_now = false;
    pthread_mutex_lock(&st->lock);
    muted_now = st->muted;
    if (!st->paused) {
        for (uint32_t bi = 0; bi < st->buffer_count; bi++) {
            AudioBuffer* b = &st->buffers[bi];
            if (!b->active || b->is_primary || !b->playing || !b->host_pcm || !b->size || !b->block_align)
                continue;
            uint32_t total_frames = b->size / b->block_align;
            if (!total_frames)
                continue;
            double step = (double)b->sample_rate / (double)out_sample_rate;
            float gl = b->gain * b->pan_l;
            float gr = b->gain * b->pan_r;
            for (uint32_t i = 0; i < frame_count; i++) {
                uint32_t f0 = (uint32_t)b->play_frame;
                if (f0 >= total_frames)
                    f0 %= total_frames;
                uint32_t f1 = f0 + 1u;
                if (f1 >= total_frames)
                    f1 = b->looping ? 0u : (total_frames - 1u);
                float frac = (float)(b->play_frame - (double)f0);
                float l0, r0, l1, r1;
                read_sample_lr(b, f0, &l0, &r0);
                read_sample_lr(b, f1, &l1, &r1);
                mix[2u * i] += (l0 + (l1 - l0) * frac) * gl;
                mix[2u * i + 1u] += (r0 + (r1 - r0) * frac) * gr;

                b->play_frame += step;
                if (b->play_frame >= (double)total_frames) {
                    if (b->looping) {
                        b->play_frame = fmod(b->play_frame, (double)total_frames);
                    } else {
                        b->play_frame = 0.0;
                        b->playing = false;
                        break;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&st->lock);

    if (muted_now) {
        memset(out_stereo, 0, (size_t)frame_count * 2u * sizeof(int16_t));
    } else {
        for (uint32_t i = 0; i < frame_count * 2u; i++) {
            float v = mix[i];
            if (v > 32767.0f)
                v = 32767.0f;
            else if (v < -32768.0f)
                v = -32768.0f;
            out_stereo[i] = (int16_t)v;
        }
    }
    if (mix != stack_mix)
        free(mix);
}

// Cooperatively pump PFLib's streaming Vorbis refill (sub_10048d40) on the main guest thread.
// Safe to invoke from PeekMessageA / MsgWaitForMultipleObjects when the sound mutex depth is 0.
void dd2_audio_tick(DD2Process* process) {
    if (!process->audio_enabled || !process->audio_state || process->in_audio_tick)
        return;
    uint32_t worker_entry = process->cfg.custom_cfg ? process->cfg.audio_worker_entry : 0x10048dd0u;
    uint32_t get_app_va = process->cfg.custom_cfg ? process->cfg.audio_get_app_va : 0x1003b6f0u;
    uint32_t get_snd_va = process->cfg.custom_cfg ? process->cfg.audio_get_snd_va : 0x1003b660u;
    uint32_t update_va = process->cfg.custom_cfg ? process->cfg.audio_update_va : 0x10048d40u;
    if (!worker_entry || !get_app_va || !get_snd_va || !update_va)
        return;
    int worker_idx = -1;
    for (uint32_t i = 0; i < process->worker_count; i++) {
        if (process->workers[i].entry == worker_entry) {
            worker_idx = (int)i;
            break;
        }
    }
    if (worker_idx < 0)
        return;
    uint32_t now = (uint32_t)((uint64_t)dd2_now_ms() + process->time_offset_ms);
    if (process->last_audio_tick_ms && (uint32_t)(now - process->last_audio_tick_ms) < 40u)
        return;

    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t impl = process->workers[worker_idx].argument;
    if (!impl)
        return;
    uint32_t stop_ptr = mem_rd32(mem, impl + 0x60u);
    if (stop_ptr && mem_rd8(mem, stop_ptr) != 0)
        return;
    if (mem_rd32(mem, impl + 0x70u) != 0) // Sound mutex currently held by guest
        return;

    process->last_audio_tick_ms = now;
    process->in_audio_tick = true;

    CpuContext saved = *cpu;
    cpu->esp -= 64u;
    push32(cpu, 0);
    recomp_dispatch(cpu, get_app_va); // TApp::GetInstance()
    uint32_t app = cpu->eax;
    if (app) {
        cpu->ecx = app;
        push32(cpu, 0);
        recomp_dispatch(cpu, get_snd_va); // TApp::GetSoundManager()
        uint32_t mgr = cpu->eax;
        if (mgr && mem_rd8(mem, mgr + 0x20u)) {
            push32(cpu, 1u);
            cpu->ecx = mgr;
            push32(cpu, 0);
            recomp_dispatch(cpu, update_va); // TSoundManager::UpdateStreams(true)
        }
    }
    *cpu = saved;
    process->in_audio_tick = false;
}
