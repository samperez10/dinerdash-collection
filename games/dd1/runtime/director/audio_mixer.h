#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dd {

struct CastMember;
class AssetManager;

struct SoundQueueItem {
    int castLib = 0;
    int memberNum = 0;
    std::string memberName;
    int loopCount = 1;
    int startTimeMs = 0;
    int endTimeMs = 0;
    int loopStartTimeMs = 0;
    int loopEndTimeMs = 0;
    // Decoded PCM reference
    const int16_t* pcm = nullptr;
    size_t frameCount = 0;
    int sampleRate = 22050;
    int channels = 1;
};

class AudioMixer {
public:
    static constexpr int kNumChannels = 8; // Director 1..8
    static constexpr int kOutRate = 44100;

    AudioMixer();
    ~AudioMixer();

    bool init(bool enableDevice);
    void shutdown();
    void setPaused(bool paused);
    void setMuted(bool muted);
    bool isMuted() const;

    void play(int ch1Based, const SoundQueueItem& item);
    void playQueued(int ch1Based);
    void queue(int ch1Based, const SoundQueueItem& item);
    void stop(int ch1Based);
    void pause(int ch1Based);
    void setVolume(int ch1Based, int vol0to255);
    int getVolume(int ch1Based) const;
    void fadeTo(int ch1Based, int targetVol, int durationMs);
    void fadeOut(int ch1Based, int durationMs);
    int getStatus(int ch1Based) const; // 0=idle, 1=loading, 2=queued, 3=playing, 4=paused
    bool isBusy(int ch1Based) const;
    std::vector<SoundQueueItem> getPlayList(int ch1Based) const;
    void setPlayList(int ch1Based, std::vector<SoundQueueItem> list);
    void clearPlayList(int ch1Based);

    // Called from audio thread or host test mixer
    void mixFrames(int16_t* outStereo, uint32_t numFrames);

    // Static SWA/MP3 decoder helper (uses miniaudio's built-in dr_mp3)
    static bool decodeSwaMp3(const uint8_t* data, size_t size,
                             std::vector<int16_t>& outPcm, int& outRate, int& outChannels);

private:
    struct ChannelState {
        bool playing = false;
        bool paused = false;
        float volume = 255.0f;
        float fadeTarget = 255.0f;
        float fadeRatePerFrame = 0.0f;
        bool fading = false;
        SoundQueueItem current;
        double playPos = 0.0; // in source frames
        int loopsRemaining = 1;
        std::vector<SoundQueueItem> queue;
    };

    mutable std::mutex mu_;
    mutable std::mutex deviceMu_;
    ChannelState ch_[kNumChannels];
    bool pausedAll_ = false;
    bool muted_ = false;
    bool deviceEnabled_ = false;
    bool deviceStarted_ = false;
    void* maDevice_ = nullptr;

    bool startOrReinitDeviceLocked();
};

} // namespace dd
