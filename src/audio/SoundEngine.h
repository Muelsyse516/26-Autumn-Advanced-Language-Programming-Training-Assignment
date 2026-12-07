#pragma once

#include <QElapsedTimer>
#include <QString>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

class SoundEngine {
public:
    enum class Cue {
        Jump,
        Land,
        Stitch,
        Reset,
        Finish,
        ButtonDown,
        ButtonUp,
        GravityFlip,
        CropRustle,
        CratePush,
        PaperPickup,
        PaperDrop,
        UiHover,
        UiClick
    };

    static constexpr int cueCount = 14;

    SoundEngine();
    ~SoundEngine();
    SoundEngine(const SoundEngine &) = delete;
    SoundEngine &operator=(const SoundEngine &) = delete;

    void enableAudio(const QString &baseDir);
    void play(Cue cue, qreal pan = 0.0);
    void setMuted(bool muted);
    void toggleMuted() { setMuted(!m_muted.load(std::memory_order_relaxed)); }
    bool isMuted() const { return m_muted.load(std::memory_order_relaxed); }
    bool hasExternalBgm() const { return m_hasBgm.load(std::memory_order_relaxed); }

    static bool selfTest();

private:
    friend class ControllerVerification;
    struct Impl;
    struct Voice {
        int cueIndex = -1;
        double position = 0.0;
        double rate = 1.0;
        float gainL = 0.0f;
        float gainR = 0.0f;
        bool active = false;
    };

    void startMixer();
    void stopMixer();
    void loadExternalBgm(const QString &baseDir);
    void updateBgmState();
    QString bgmStatus(const QString &field) const;
    void closeBgm();
    void mixBlock(short *interleavedStereo, int frames);

    std::array<std::vector<float>, cueCount> m_clips;
    std::array<Voice, 16> m_voices;
    std::array<qint64, cueCount> m_lastPlayedMs{};
    QElapsedTimer m_clock;
    std::mutex m_mutex;
    std::atomic<bool> m_muted{false};
    std::atomic<bool> m_enabled{false};
    std::atomic<bool> m_hasBgm{false};
    quint32 m_jitterSeed = 0x51a7c3u;
    std::unique_ptr<Impl> m_impl;
};
