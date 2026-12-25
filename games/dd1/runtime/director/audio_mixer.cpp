#include "audio_mixer.h"

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_FLAC
#define MA_NO_WAV
#ifndef DD_ANDROID_APP
#define MA_NO_DEVICE_IO
#endif
#include "miniaudio.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dd {

#ifdef DD_ANDROID_APP
static void audioDataCallback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
    auto* mixer = static_cast<AudioMixer*>(pDevice->pUserData);
    if (mixer) {
        mixer->mixFrames(static_cast<int16_t*>(pOutput), frameCount);
    } else {
        std::memset(pOutput, 0, frameCount * 2 * sizeof(int16_t));
    }
}
#endif

AudioMixer::AudioMixer() = default;

AudioMixer::~AudioMixer() {
    shutdown();
}

bool AudioMixer::startOrReinitDeviceLocked() {
#ifdef DD_ANDROID_APP
    if (maDevice_) {
        auto* dev = static_cast<ma_device*>(maDevice_);
        if (ma_device_get_state(dev) == ma_device_state_started) {
            deviceStarted_ = true;
            return true;
        }
        if (ma_device_start(dev) == MA_SUCCESS) {
            deviceStarted_ = true;
            return true;
        }
        // Android invalidated/evicted the AAudio/OpenSL stream while backgrounded — recreate it.
        ma_device_uninit(dev);
        delete dev;
        maDevice_ = nullptr;
        deviceStarted_ = false;
    }

    auto* dev = new ma_device();
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate = kOutRate;
    cfg.dataCallback = audioDataCallback;
    cfg.pUserData = this;
    if (ma_device_init(nullptr, &cfg, dev) == MA_SUCCESS) {
        if (ma_device_start(dev) == MA_SUCCESS) {
            maDevice_ = dev;
            deviceStarted_ = true;
            return true;
        }
        ma_device_uninit(dev);
    }
    delete dev;
    return false;
#else
    return true;
#endif
}

bool AudioMixer::init(bool enableDevice) {
    std::lock_guard<std::mutex> dlk(deviceMu_);
    deviceEnabled_ = enableDevice;
#ifdef DD_ANDROID_APP
    if (enableDevice && !deviceStarted_) {
        return startOrReinitDeviceLocked();
    }
#endif
    return true;
}

void AudioMixer::shutdown() {
    std::lock_guard<std::mutex> dlk(deviceMu_);
    deviceEnabled_ = false;
#ifdef DD_ANDROID_APP
    if (maDevice_) {
        auto* dev = static_cast<ma_device*>(maDevice_);
        ma_device_uninit(dev);
        delete dev;
        maDevice_ = nullptr;
        deviceStarted_ = false;
    }
#endif
}

void AudioMixer::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        pausedAll_ = paused;
    }
#ifdef DD_ANDROID_APP
    std::lock_guard<std::mutex> dlk(deviceMu_);
    if (paused) {
        if (maDevice_) {
            auto* dev = static_cast<ma_device*>(maDevice_);
            ma_device_stop(dev);
            deviceStarted_ = false;
        }
    } else if (deviceEnabled_) {
        startOrReinitDeviceLocked();
    }
#endif
}

void AudioMixer::setMuted(bool muted) {
    std::lock_guard<std::mutex> lk(mu_);
    muted_ = muted;
}

bool AudioMixer::isMuted() const {
    std::lock_guard<std::mutex> lk(mu_);
    return muted_;
}

static int clampCh(int ch1Based) {
    return std::clamp(ch1Based - 1, 0, AudioMixer::kNumChannels - 1);
}

void AudioMixer::play(int ch1Based, const SoundQueueItem& item) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    c.current = item;
    c.playPos = (item.startTimeMs > 0) ? (item.startTimeMs * double(item.sampleRate) / 1000.0) : 0.0;
    c.loopsRemaining = (item.loopCount == 0) ? -1 : item.loopCount; // 0 in Director = infinite loop
    c.playing = (item.pcm != nullptr && item.frameCount > 0);
    c.paused = false;
}

void AudioMixer::playQueued(int ch1Based) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    if (c.paused && c.current.pcm) {
        c.paused = false;
        c.playing = true;
        return;
    }
    if (!c.playing) {
        while (!c.queue.empty()) {
            SoundQueueItem next = std::move(c.queue.front());
            c.queue.erase(c.queue.begin());
            if (!next.pcm || next.frameCount == 0) continue;
            c.current = std::move(next);
            c.playPos = (c.current.startTimeMs > 0) ? (c.current.startTimeMs * double(c.current.sampleRate) / 1000.0) : 0.0;
            c.loopsRemaining = (c.current.loopCount == 0) ? -1 : c.current.loopCount;
            c.playing = true;
            c.paused = false;
            return;
        }
    }
}

void AudioMixer::queue(int ch1Based, const SoundQueueItem& item) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    c.queue.push_back(item);
}

void AudioMixer::stop(int ch1Based) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    c.playing = false;
    c.paused = false;
    c.fading = false;
    c.current = {};
    c.queue.clear();
}

void AudioMixer::pause(int ch1Based) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    if (c.playing) c.paused = true;
}

void AudioMixer::setVolume(int ch1Based, int vol0to255) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    c.volume = static_cast<float>(std::clamp(vol0to255, 0, 255));
    c.fading = false;
}

int AudioMixer::getVolume(int ch1Based) const {
    std::lock_guard<std::mutex> lk(mu_);
    return static_cast<int>(std::lround(ch_[clampCh(ch1Based)].volume));
}

void AudioMixer::fadeTo(int ch1Based, int targetVol, int durationMs) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& c = ch_[clampCh(ch1Based)];
    float tgt = static_cast<float>(std::clamp(targetVol, 0, 255));
    if (durationMs <= 0) {
        c.volume = tgt;
        c.fading = false;
        return;
    }
    float totalFrames = (durationMs / 1000.0f) * kOutRate;
    c.fadeTarget = tgt;
    c.fadeRatePerFrame = (tgt - c.volume) / std::max(1.0f, totalFrames);
    c.fading = true;
}

void AudioMixer::fadeOut(int ch1Based, int durationMs) {
    fadeTo(ch1Based, 0, durationMs);
}

int AudioMixer::getStatus(int ch1Based) const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto& c = ch_[clampCh(ch1Based)];
    if (c.paused) return 4;
    if (c.playing) return 3;
    if (!c.queue.empty()) return 2;
    return 0;
}

bool AudioMixer::isBusy(int ch1Based) const {
    int st = getStatus(ch1Based);
    return st == 3 || st == 4;
}

std::vector<SoundQueueItem> AudioMixer::getPlayList(int ch1Based) const {
    std::lock_guard<std::mutex> lk(mu_);
    return ch_[clampCh(ch1Based)].queue;
}

void AudioMixer::setPlayList(int ch1Based, std::vector<SoundQueueItem> list) {
    std::lock_guard<std::mutex> lk(mu_);
    ch_[clampCh(ch1Based)].queue = std::move(list);
}

void AudioMixer::clearPlayList(int ch1Based) {
    std::lock_guard<std::mutex> lk(mu_);
    ch_[clampCh(ch1Based)].queue.clear();
}

void AudioMixer::mixFrames(int16_t* outStereo, uint32_t numFrames) {
    std::memset(outStereo, 0, numFrames * 2 * sizeof(int16_t));
    std::lock_guard<std::mutex> lk(mu_);
    if (pausedAll_) return;

    std::vector<float> acc(numFrames * 2, 0.0f);
    for (int ci = 0; ci < kNumChannels; ++ci) {
        auto& c = ch_[ci];
        if (!c.playing || c.paused) continue;

        for (uint32_t f = 0; f < numFrames; ++f) {
            if (!c.playing) break;

            if (c.fading) {
                c.volume += c.fadeRatePerFrame;
                if ((c.fadeRatePerFrame < 0 && c.volume <= c.fadeTarget) ||
                    (c.fadeRatePerFrame > 0 && c.volume >= c.fadeTarget)) {
                    c.volume = c.fadeTarget;
                    c.fading = false;
                }
            }

            if (!c.current.pcm || c.current.frameCount == 0) {
                c.playing = false;
                break;
            }

            double fullFrames = double(c.current.frameCount);
            double endFrame = fullFrames;
            if (c.current.endTimeMs > 0) {
                double reqEnd = c.current.endTimeMs * double(c.current.sampleRate) / 1000.0;
                double fullMs = (fullFrames * 1000.0) / std::max(1.0, double(c.current.sampleRate));
                // Avoid integer-ms truncation clipping the final 1-2 samples when Lingo passes #endTime: member.duration
                if (std::fabs(double(c.current.endTimeMs) - fullMs) > 2.0) {
                    endFrame = std::min(fullFrames, reqEnd);
                }
            }

            if (c.playPos >= endFrame) {
                double overflow = c.playPos - endFrame;
                if (c.loopsRemaining < 0 || --c.loopsRemaining > 0) {
                    double loopStart = (c.current.loopStartTimeMs > 0)
                                           ? (c.current.loopStartTimeMs * double(c.current.sampleRate) / 1000.0)
                                           : 0.0;
                    c.playPos = loopStart + overflow;
                } else if (!c.queue.empty()) {
                    bool loadedNext = false;
                    while (!c.queue.empty()) {
                        SoundQueueItem next = std::move(c.queue.front());
                        c.queue.erase(c.queue.begin());
                        if (!next.pcm || next.frameCount == 0) continue;
                        double prevRate = double(std::max(1, c.current.sampleRate));
                        c.current = std::move(next);
                        double nextStart = (c.current.startTimeMs > 0)
                                               ? (c.current.startTimeMs * double(c.current.sampleRate) / 1000.0)
                                               : 0.0;
                        c.playPos = nextStart + overflow * (double(c.current.sampleRate) / prevRate);
                        c.loopsRemaining = (c.current.loopCount == 0) ? -1 : c.current.loopCount;
                        loadedNext = true;
                        break;
                    }
                    if (!loadedNext) {
                        c.playing = false;
                        break;
                    }
                } else {
                    c.playing = false;
                    break;
                }
            }

            // Linear interpolation between adjacent samples (peeking sample 0 of next queued/looping bar at the end)
            size_t idx0 = std::min(static_cast<size_t>(c.playPos), c.current.frameCount - 1);
            float frac = static_cast<float>(std::clamp(c.playPos - double(idx0), 0.0, 1.0));
            float s0l = 0.0f, s0r = 0.0f, s1l = 0.0f, s1r = 0.0f;
            if (c.current.channels == 1) {
                s0l = s0r = static_cast<float>(c.current.pcm[idx0]);
            } else {
                s0l = static_cast<float>(c.current.pcm[idx0 * 2 + 0]);
                s0r = static_cast<float>(c.current.pcm[idx0 * 2 + 1]);
            }
            if (idx0 + 1 < c.current.frameCount) {
                if (c.current.channels == 1) {
                    s1l = s1r = static_cast<float>(c.current.pcm[idx0 + 1]);
                } else {
                    s1l = static_cast<float>(c.current.pcm[(idx0 + 1) * 2 + 0]);
                    s1r = static_cast<float>(c.current.pcm[(idx0 + 1) * 2 + 1]);
                }
            } else {
                // Smoothly bridge the final fractional sample into the next looping/queued bar
                const SoundQueueItem* nextIt = nullptr;
                size_t nextIdx = 0;
                if (c.loopsRemaining < 0 || c.loopsRemaining > 1) {
                    nextIt = &c.current;
                    if (c.current.loopStartTimeMs > 0) {
                        nextIdx = std::min(c.current.frameCount - 1,
                                           static_cast<size_t>(c.current.loopStartTimeMs * double(c.current.sampleRate) / 1000.0));
                    }
                } else {
                    for (const auto& q : c.queue) {
                        if (q.pcm && q.frameCount > 0) {
                            nextIt = &q;
                            if (q.startTimeMs > 0) {
                                nextIdx = std::min(q.frameCount - 1,
                                                   static_cast<size_t>(q.startTimeMs * double(q.sampleRate) / 1000.0));
                            }
                            break;
                        }
                    }
                }
                if (nextIt) {
                    if (nextIt->channels == 1) {
                        s1l = s1r = static_cast<float>(nextIt->pcm[nextIdx]);
                    } else {
                        s1l = static_cast<float>(nextIt->pcm[nextIdx * 2 + 0]);
                        s1r = static_cast<float>(nextIt->pcm[nextIdx * 2 + 1]);
                    }
                } else {
                    s1l = s0l;
                    s1r = s0r;
                }
            }
            float gain = c.volume / 255.0f;
            acc[f * 2 + 0] += (s0l + (s1l - s0l) * frac) * gain;
            acc[f * 2 + 1] += (s0r + (s1r - s0r) * frac) * gain;
            c.playPos += double(c.current.sampleRate) / double(kOutRate);
        }
    }

    if (muted_) {
        std::memset(outStereo, 0, numFrames * 2 * sizeof(int16_t));
        return;
    }

    for (uint32_t i = 0; i < numFrames * 2; ++i) {
        outStereo[i] = static_cast<int16_t>(std::clamp(acc[i], -32767.0f, 32767.0f));
    }
}

bool AudioMixer::decodeSwaMp3(const uint8_t* data, size_t size,
                              std::vector<int16_t>& outPcm, int& outRate, int& outChannels) {
    if (!data || size < 16) return false;
    auto rdBE32 = [](const uint8_t* p) -> uint32_t {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    };

    // Parse 320-byte Macromedia Shockwave Audio (SWA) header for exact gapless MP3 trim offsets:
    //   [0]=320 (header size), [4]=3 (MP3), [8]=sampleRate, [12]=bitRate,
    //   [16]=leading MP3 encoder delay in frames, [20]=exact true sample frame count.
    size_t start = 0;
    uint32_t swaDelayFrames = 0;
    uint32_t swaSampleFrames = 0;
    if (size > 324 && rdBE32(data) == 320 && rdBE32(data + 4) == 3) {
        swaDelayFrames = rdBE32(data + 16);
        swaSampleFrames = rdBE32(data + 20);
        start = 324;
    }
    // Verify sync or scan forward
    bool found = false;
    for (size_t i = start; i + 2 < size; ++i) {
        if (data[i] == 0xFF && (data[i + 1] & 0xE0) == 0xE0 && ((data[i + 1] & 0x06) != 0)) {
            start = i;
            found = true;
            break;
        }
    }
    if (!found) return false;

    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 0, 0);
    cfg.encodingFormat = ma_encoding_format_mp3;
    ma_decoder dec;
    if (ma_decoder_init_memory(data + start, size - start, &cfg, &dec) != MA_SUCCESS) {
        return false;
    }

    outRate = static_cast<int>(dec.outputSampleRate);
    outChannels = static_cast<int>(dec.outputChannels);
    outPcm.clear();

    constexpr ma_uint64 kChunkFrames = 4096;
    std::vector<int16_t> buf(kChunkFrames * static_cast<size_t>(std::max(1, outChannels)));
    for (;;) {
        ma_uint64 readFrames = 0;
        ma_result res = ma_decoder_read_pcm_frames(&dec, buf.data(), kChunkFrames, &readFrames);
        if (readFrames > 0) {
            outPcm.insert(outPcm.end(), buf.begin(), buf.begin() + static_cast<ptrdiff_t>(readFrames * outChannels));
        }
        if (res != MA_SUCCESS || readFrames < kChunkFrames) break;
    }
    ma_decoder_uninit(&dec);

    // Trim MP3 encoder leading delay & trailing padding using SWA header metadata for seamless looping
    if (swaSampleFrames > 0 && outChannels > 0) {
        const size_t ch = static_cast<size_t>(outChannels);
        const size_t totalFrames = outPcm.size() / ch;
        if (swaDelayFrames < totalFrames) {
            const size_t keepFrames = std::min<size_t>(swaSampleFrames, totalFrames - swaDelayFrames);
            if (keepFrames > 0) {
                std::vector<int16_t> trimmed(
                    outPcm.begin() + static_cast<ptrdiff_t>(size_t(swaDelayFrames) * ch),
                    outPcm.begin() + static_cast<ptrdiff_t>((size_t(swaDelayFrames) + keepFrames) * ch));
                outPcm = std::move(trimmed);
            }
        }
    }
    return !outPcm.empty();
}

} // namespace dd
