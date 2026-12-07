#include "audio/SoundEngine.h"

#include <QDir>
#include <QFileInfo>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <thread>

#ifdef Q_OS_WIN
#include <QThread>
#include <qt_windows.h>
#include <mmsystem.h>
#endif

namespace {
constexpr int sampleRate = 44100;
constexpr int bufferFrames = 1024;
constexpr int bufferCount = 3;
constexpr float sfxMixGain = 1.10f;
constexpr int sfxPcmPeak = 32000;

struct Rng {
    quint32 state = 2463534242u;
    explicit Rng(quint32 seed) : state(seed ? seed : 2463534242u) {}
    float next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (static_cast<int>(state >> 8) / 8388608.0f) - 1.0f;
    }
};

struct OnePole {
    float z = 0.0f;
    float lowpass(float input, float cutoffHz)
    {
        const float alpha = 1.0f - std::exp(-2.0f * float(M_PI) * cutoffHz / sampleRate);
        z += alpha * (input - z);
        return z;
    }
    float highpass(float input, float cutoffHz)
    {
        return input - lowpass(input, cutoffHz);
    }
};

void addTone(std::vector<float> &out, float startSec, float durationSec,
             float startHz, float endHz, float amplitude, float decayPower,
             float harmonic2 = 0.22f, float harmonic3 = 0.07f)
{
    const int begin = std::max(0, int(startSec * sampleRate));
    const int count = std::max(1, int(durationSec * sampleRate));
    const int end = std::min<int>(int(out.size()), begin + count);
    double phase = 0.0;
    for (int i = begin; i < end; ++i) {
        const float t = float(i - begin) / float(count);
        const float hz = startHz + (endHz - startHz) * t;
        phase += 2.0 * M_PI * hz / sampleRate;
        const float attack = std::min(1.0f, float(i - begin) / (0.0045f * sampleRate));
        const float env = attack * std::pow(1.0f - t, decayPower);
        const float wave = float(std::sin(phase))
            + harmonic2 * float(std::sin(phase * 2.0))
            + harmonic3 * float(std::sin(phase * 3.0));
        out[i] += wave * env * amplitude;
    }
}

void addBell(std::vector<float> &out, float startSec, float durationSec, float hz, float amplitude)
{
    const int begin = std::max(0, int(startSec * sampleRate));
    const int count = std::max(1, int(durationSec * sampleRate));
    const int end = std::min<int>(int(out.size()), begin + count);
    double p1 = 0.0, p2 = 0.0, p3 = 0.0;
    for (int i = begin; i < end; ++i) {
        const float t = float(i - begin) / float(count);
        p1 += 2.0 * M_PI * hz / sampleRate;
        p2 += 2.0 * M_PI * (hz * 2.003) / sampleRate;
        p3 += 2.0 * M_PI * (hz * 3.012) / sampleRate;
        const float attack = std::min(1.0f, float(i - begin) / (0.003f * sampleRate));
        const float env1 = attack * std::exp(-t * 4.4f);
        const float env2 = attack * std::exp(-t * 8.5f);
        const float env3 = attack * std::exp(-t * 14.0f);
        const float sample = 0.72f * float(std::sin(p1)) * env1
            + 0.22f * float(std::sin(p2)) * env2
            + 0.09f * float(std::sin(p3)) * env3;
        out[i] += sample * amplitude;
    }
}

void addPaperNoise(std::vector<float> &out, float startSec, float durationSec,
                   float lowHz, float highHz, float amplitude, quint32 seed, float decayPower = 1.8f)
{
    const int begin = std::max(0, int(startSec * sampleRate));
    const int count = std::max(1, int(durationSec * sampleRate));
    const int end = std::min<int>(int(out.size()), begin + count);
    Rng rng(seed);
    OnePole hp, lp;
    for (int i = begin; i < end; ++i) {
        const float t = float(i - begin) / float(count);
        const float attack = std::min(1.0f, float(i - begin) / (0.005f * sampleRate));
        const float env = attack * std::pow(1.0f - t, decayPower);
        const float raw = rng.next();
        const float band = lp.lowpass(hp.highpass(raw, lowHz), highHz);
        out[i] += band * env * amplitude;
    }
}

void normalizePeak(std::vector<float> &clip, float targetPeak)
{
    float peak = 0.0f;
    for (float s : clip)
        peak = std::max(peak, std::abs(s));
    if (peak > 1e-5f) {
        const float scale = targetPeak / peak;
        for (float &s : clip)
            s *= scale;
    }
}

std::vector<float> buildJump()
{
    std::vector<float> clip(int(0.115 * sampleRate), 0.0f);
    addTone(clip, 0.0f, 0.085f, 225.0f, 515.0f, 0.55f, 2.2f, 0.24f, 0.05f);
    addTone(clip, 0.01f, 0.055f, 440.0f, 680.0f, 0.20f, 2.8f, 0.10f, 0.0f);
    addPaperNoise(clip, 0.0f, 0.068f, 1100.0f, 3800.0f, 0.34f, 101u, 2.1f);
    normalizePeak(clip, 0.50f);
    return clip;
}

std::vector<float> buildLand()
{
    std::vector<float> clip(int(0.085 * sampleRate), 0.0f);
    addTone(clip, 0.0f, 0.068f, 142.0f, 56.0f, 0.58f, 2.6f, 0.16f, 0.0f);
    addPaperNoise(clip, 0.0f, 0.052f, 420.0f, 2100.0f, 0.36f, 202u, 2.3f);
    normalizePeak(clip, 0.36f);
    return clip;
}

std::vector<float> buildStitch()
{
    std::vector<float> clip(int(0.24 * sampleRate), 0.0f);
    // Crisp magnetic paper double-snap ("ka-tak") + warm mint chime.
    addPaperNoise(clip, 0.0f, 0.022f, 1400.0f, 5200.0f, 0.42f, 303u, 2.4f);
    addTone(clip, 0.0f, 0.030f, 360.0f, 190.0f, 0.32f, 2.8f, 0.1f, 0.0f);
    addPaperNoise(clip, 0.025f, 0.026f, 1800.0f, 6000.0f, 0.45f, 307u, 2.6f);
    addBell(clip, 0.022f, 0.205f, 659.25f, 0.38f); // E5
    addBell(clip, 0.036f, 0.195f, 987.77f, 0.24f); // B5
    normalizePeak(clip, 0.48f);
    return clip;
}

std::vector<float> buildButtonDown()
{
    std::vector<float> clip(int(0.24 * sampleRate), 0.0f);
    addPaperNoise(clip, 0.0f, 0.018f, 1600.0f, 5500.0f, 0.32f, 401u, 2.5f);
    addBell(clip, 0.004f, 0.18f, 523.25f, 0.36f); // C5
    addBell(clip, 0.038f, 0.195f, 783.99f, 0.32f); // G5
    normalizePeak(clip, 0.46f);
    return clip;
}

std::vector<float> buildButtonUp()
{
    std::vector<float> clip(int(0.14 * sampleRate), 0.0f);
    addPaperNoise(clip, 0.0f, 0.016f, 900.0f, 3000.0f, 0.24f, 409u, 2.3f);
    addBell(clip, 0.004f, 0.12f, 392.00f, 0.28f); // G4
    addBell(clip, 0.028f, 0.105f, 293.66f, 0.20f); // D4
    normalizePeak(clip, 0.34f);
    return clip;
}

std::vector<float> buildGravityFlip()
{
    std::vector<float> clip(int(0.27 * sampleRate), 0.0f);
    addBell(clip, 0.0f, 0.21f, 523.25f, 0.22f);
    addBell(clip, 0.028f, 0.21f, 659.25f, 0.24f);
    addBell(clip, 0.056f, 0.20f, 987.77f, 0.22f);
    addPaperNoise(clip, 0.0f, 0.11f, 2200.0f, 5600.0f, 0.16f, 509u, 1.8f);
    normalizePeak(clip, 0.38f);
    return clip;
}

std::vector<float> buildCropRustle()
{
    std::vector<float> clip(int(0.066 * sampleRate), 0.0f);
    addPaperNoise(clip, 0.0f, 0.064f, 950.0f, 2900.0f, 0.48f, 607u, 1.7f);
    addTone(clip, 0.0f, 0.037f, 260.0f, 310.0f, 0.10f, 2.2f, 0.0f, 0.0f);
    normalizePeak(clip, 0.21f);
    return clip;
}

std::vector<float> buildCratePush()
{
    std::vector<float> clip(int(0.072 * sampleRate), 0.0f);
    addPaperNoise(clip, 0.0f, 0.068f, 260.0f, 1100.0f, 0.52f, 709u, 1.5f);
    addTone(clip, 0.0f, 0.052f, 118.0f, 92.0f, 0.20f, 1.8f, 0.15f, 0.0f);
    normalizePeak(clip, 0.22f);
    return clip;
}

std::vector<float> buildPaperPickup()
{
    std::vector<float> clip(int(0.068 * sampleRate), 0.0f);
    // Crisp light cardstock lift whisper.
    addPaperNoise(clip, 0.0f, 0.062f, 1400.0f, 4800.0f, 0.45f, 743u, 1.9f);
    addTone(clip, 0.0f, 0.042f, 290.0f, 430.0f, 0.16f, 2.5f, 0.10f, 0.0f);
    normalizePeak(clip, 0.26f);
    return clip;
}

std::vector<float> buildPaperDrop()
{
    std::vector<float> clip(int(0.072 * sampleRate), 0.0f);
    // Soft paper sheet settling back on the desk.
    addPaperNoise(clip, 0.0f, 0.056f, 650.0f, 2600.0f, 0.44f, 757u, 2.1f);
    addTone(clip, 0.0f, 0.048f, 195.0f, 112.0f, 0.22f, 2.4f, 0.08f, 0.0f);
    normalizePeak(clip, 0.25f);
    return clip;
}

std::vector<float> buildReset()
{
    std::vector<float> clip(int(0.28 * sampleRate), 0.0f);
    // Crumpled paper bursts + soft descending sigh.
    addPaperNoise(clip, 0.0f, 0.075f, 700.0f, 3600.0f, 0.48f, 809u, 1.6f);
    addPaperNoise(clip, 0.045f, 0.090f, 1100.0f, 4600.0f, 0.44f, 821u, 1.8f);
    addPaperNoise(clip, 0.105f, 0.105f, 600.0f, 2600.0f, 0.35f, 827u, 2.0f);
    addTone(clip, 0.015f, 0.16f, 330.0f, 246.9f, 0.30f, 1.9f, 0.18f, 0.0f);
    addTone(clip, 0.105f, 0.16f, 246.9f, 164.8f, 0.26f, 2.2f, 0.12f, 0.0f);
    normalizePeak(clip, 0.48f);
    return clip;
}

std::vector<float> buildFinish()
{
    std::vector<float> clip(int(0.86 * sampleRate), 0.0f);
    constexpr std::array notes{523.25f, 659.25f, 783.99f, 987.77f, 1174.66f, 1567.98f};
    for (int i = 0; i < int(notes.size()); ++i)
        addBell(clip, i * 0.054f, 0.46f, notes[i], 0.34f - i * 0.02f);
    addPaperNoise(clip, 0.02f, 0.065f, 1800.0f, 5600.0f, 0.22f, 907u, 2.2f);
    normalizePeak(clip, 0.56f);
    return clip;
}

std::vector<float> buildUiHover()
{
    std::vector<float> clip(int(0.028 * sampleRate), 0.0f);
    addTone(clip, 0.0f, 0.022f, 880.0f, 740.0f, 0.32f, 3.0f, 0.08f, 0.0f);
    addPaperNoise(clip, 0.0f, 0.022f, 1800.0f, 4500.0f, 0.20f, 1009u, 2.6f);
    normalizePeak(clip, 0.16f);
    return clip;
}

std::vector<float> buildUiClick()
{
    std::vector<float> clip(int(0.095 * sampleRate), 0.0f);
    addPaperNoise(clip, 0.0f, 0.075f, 1050.0f, 3600.0f, 0.36f, 1103u, 1.9f);
    addBell(clip, 0.004f, 0.085f, 440.0f, 0.26f);
    addBell(clip, 0.022f, 0.072f, 659.25f, 0.18f);
    normalizePeak(clip, 0.34f);
    return clip;
}

int cooldownFor(SoundEngine::Cue cue)
{
    switch (cue) {
    case SoundEngine::Cue::CropRustle: return 120;
    case SoundEngine::Cue::CratePush: return 175;
    case SoundEngine::Cue::PaperPickup: return 65;
    case SoundEngine::Cue::PaperDrop: return 65;
    case SoundEngine::Cue::UiHover: return 55;
    default: return 18;
    }
}
}

struct SoundEngine::Impl {
#ifdef Q_OS_WIN
    QThread controlThread;
    QObject *control = nullptr;
    enum class BgmState { Ready, Playing, Paused };
    BgmState bgmState = BgmState::Ready;
    HWAVEOUT waveOut = nullptr;
    HANDLE event = nullptr;
    std::array<WAVEHDR, bufferCount> headers{};
    std::array<std::vector<short>, bufferCount> buffers;
    std::thread thread;
    std::atomic<bool> running{false};
#endif
};

SoundEngine::SoundEngine()
    : m_clips{buildJump(), buildLand(), buildStitch(), buildReset(), buildFinish(),
              buildButtonDown(), buildButtonUp(), buildGravityFlip(),
              buildCropRustle(), buildCratePush(), buildPaperPickup(), buildPaperDrop(),
              buildUiHover(), buildUiClick()},
      m_impl(std::make_unique<Impl>())
{
    m_clock.start();
}

SoundEngine::~SoundEngine()
{
#ifdef Q_OS_WIN
    if (m_impl->control) {
        m_impl->controlThread.quit();
        m_impl->controlThread.wait();
    }
#endif
}

void SoundEngine::enableAudio(const QString &baseDir)
{
#ifdef Q_OS_WIN
    if (!m_impl->control) {
        // WinMM device startup and MCI commands can block. Keep them off the GUI thread.
        auto &thread = m_impl->controlThread;
        auto *control = m_impl->control = new QObject;
        control->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, control, [this] {
            closeBgm();
            stopMixer();
        });
        QObject::connect(&thread, &QThread::finished, control, &QObject::deleteLater);
        thread.start();
    }
    QMetaObject::invokeMethod(m_impl->control, [this, baseDir] {
        if (!m_enabled.exchange(true))
            startMixer();
        if (!hasExternalBgm() && !baseDir.isEmpty())
            loadExternalBgm(baseDir);
    }, Qt::QueuedConnection);
#else
    Q_UNUSED(baseDir);
    m_enabled.store(true, std::memory_order_relaxed);
#endif
}

void SoundEngine::startMixer()
{
#ifdef Q_OS_WIN
    if (m_impl->waveOut)
        return;
    m_impl->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_impl->event)
        return;
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = sampleRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = fmt.nChannels * (fmt.wBitsPerSample / 8);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    if (waveOutOpen(&m_impl->waveOut, WAVE_MAPPER, &fmt,
                    reinterpret_cast<DWORD_PTR>(m_impl->event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(m_impl->event);
        m_impl->event = nullptr;
        m_impl->waveOut = nullptr;
        return;
    }
    for (int i = 0; i < bufferCount; ++i) {
        m_impl->buffers[i].assign(bufferFrames * 2, 0);
        auto &hdr = m_impl->headers[i];
        hdr = {};
        hdr.lpData = reinterpret_cast<LPSTR>(m_impl->buffers[i].data());
        hdr.dwBufferLength = DWORD(m_impl->buffers[i].size() * sizeof(short));
        waveOutPrepareHeader(m_impl->waveOut, &hdr, sizeof(WAVEHDR));
        waveOutWrite(m_impl->waveOut, &hdr, sizeof(WAVEHDR));
    }
    m_impl->running.store(true);
    m_impl->thread = std::thread([this] {
        while (m_impl->running.load(std::memory_order_relaxed)) {
            WaitForSingleObject(m_impl->event, 35);
            if (!m_impl->running.load(std::memory_order_relaxed))
                break;
            for (int i = 0; i < bufferCount; ++i) {
                auto &hdr = m_impl->headers[i];
                if (hdr.dwFlags & WHDR_DONE) {
                    mixBlock(m_impl->buffers[i].data(), bufferFrames);
                    waveOutWrite(m_impl->waveOut, &hdr, sizeof(WAVEHDR));
                }
            }
        }
    });
#endif
}

void SoundEngine::stopMixer()
{
#ifdef Q_OS_WIN
    if (!m_impl->waveOut)
        return;
    m_impl->running.store(false);
    if (m_impl->event)
        SetEvent(m_impl->event);
    if (m_impl->thread.joinable())
        m_impl->thread.join();
    waveOutReset(m_impl->waveOut);
    for (int i = 0; i < bufferCount; ++i) {
        if (m_impl->headers[i].dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(m_impl->waveOut, &m_impl->headers[i], sizeof(WAVEHDR));
    }
    waveOutClose(m_impl->waveOut);
    m_impl->waveOut = nullptr;
    if (m_impl->event) {
        CloseHandle(m_impl->event);
        m_impl->event = nullptr;
    }
#endif
}

void SoundEngine::mixBlock(short *interleavedStereo, int frames)
{
    const bool muted = m_muted.load(std::memory_order_relaxed);
    if (muted) {
        std::fill(interleavedStereo, interleavedStereo + frames * 2, short(0));
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &voice : m_voices) {
            if (!voice.active)
                continue;
            voice.position += voice.rate * frames;
            if (voice.position >= double(m_clips[voice.cueIndex].size() - 1))
                voice.active = false;
        }
        return;
    }

    std::array<float, bufferFrames * 2> accum{};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &voice : m_voices) {
            if (!voice.active)
                continue;
            const auto &clip = m_clips[voice.cueIndex];
            const int maxIdx = int(clip.size()) - 2;
            for (int f = 0; f < frames; ++f) {
                const int idx = int(voice.position);
                if (idx > maxIdx) {
                    voice.active = false;
                    break;
                }
                const float frac = float(voice.position - idx);
                const float sample = clip[idx] + (clip[idx + 1] - clip[idx]) * frac;
                accum[f * 2] += sample * voice.gainL;
                accum[f * 2 + 1] += sample * voice.gainR;
                voice.position += voice.rate;
            }
        }
    }
    for (int i = 0; i < frames * 2; ++i) {
        // Keep headroom below full-scale PCM even when several cues overlap.
        const float soft = std::tanh(accum[i] * sfxMixGain);
        interleavedStereo[i] = short(soft * sfxPcmPeak);
    }
}

void SoundEngine::play(Cue cue, qreal pan)
{
    if (!m_enabled.load(std::memory_order_relaxed) || m_muted.load(std::memory_order_relaxed))
        return;
    const int idx = static_cast<int>(cue);
    if (idx < 0 || idx >= cueCount)
        return;
    const qint64 now = m_clock.elapsed();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_lastPlayedMs[idx] > 0 && now - m_lastPlayedMs[idx] < cooldownFor(cue))
        return;
    m_lastPlayedMs[idx] = now;

    // Subtle organic pitch jitter so repeated footsteps/jumps feel alive.
    m_jitterSeed = m_jitterSeed * 1664525u + 1013904223u;
    const double jitter = ((int(m_jitterSeed >> 16) & 0xfff) / 4095.0 - 0.5) * 0.055;
    const double rate = (cue == Cue::Finish) ? 1.0 : (1.0 + jitter);

    const float p = float(qBound(-0.65, pan, 0.65));
    const float angle = (p + 1.0f) * float(M_PI) * 0.25f;
    const float gainL = std::cos(angle);
    const float gainR = std::sin(angle);

    Voice *slot = nullptr;
    for (auto &v : m_voices) {
        if (!v.active) {
            slot = &v;
            break;
        }
    }
    if (!slot)
        slot = &m_voices[0];
    slot->cueIndex = idx;
    slot->position = 0.0;
    slot->rate = rate;
    slot->gainL = gainL;
    slot->gainR = gainR;
    slot->active = true;
}

void SoundEngine::loadExternalBgm(const QString &baseDir)
{
#ifdef Q_OS_WIN
    const QStringList candidates{
        QDir(baseDir).filePath(QStringLiteral("audio")),
        QDir(baseDir).filePath(QStringLiteral("../audio"))
    };
    const QStringList preferred{
        QStringLiteral("bgm.mp3"), QStringLiteral("bgm.wav"),
        QStringLiteral("bgm.m4a"), QStringLiteral("bgm.wma")
    };
    QString foundPath;
    for (const auto &dirPath : candidates) {
        QDir dir(dirPath);
        if (!dir.exists())
            continue;
        for (const auto &name : preferred) {
            const QString candidate = dir.filePath(name);
            if (QFileInfo::exists(candidate)) {
                foundPath = QDir::toNativeSeparators(QFileInfo(candidate).absoluteFilePath());
                break;
            }
        }
        if (foundPath.isEmpty()) {
            const auto anyAudio = dir.entryInfoList(
                {QStringLiteral("*.mp3"), QStringLiteral("*.wav"), QStringLiteral("*.m4a")},
                QDir::Files, QDir::Name);
            if (!anyAudio.isEmpty())
                foundPath = QDir::toNativeSeparators(anyAudio.first().absoluteFilePath());
        }
        if (!foundPath.isEmpty())
            break;
    }
    if (foundPath.isEmpty())
        return;
    const QString openCmd = QStringLiteral("open \"%1\" type mpegvideo alias twiw_bgm").arg(foundPath);
    if (mciSendStringW(reinterpret_cast<LPCWSTR>(openCmd.utf16()), nullptr, 0, nullptr) != 0)
        return;
    m_hasBgm.store(true, std::memory_order_relaxed);
    updateBgmState();
#else
    Q_UNUSED(baseDir);
#endif
}

void SoundEngine::updateBgmState()
{
#ifdef Q_OS_WIN
    if (!hasExternalBgm())
        return;
    using State = Impl::BgmState;
    auto &state = m_impl->bgmState;
    if (m_muted.load(std::memory_order_relaxed)) {
        if (state == State::Playing) {
            mciSendStringW(L"setaudio twiw_bgm volume to 0", nullptr, 0, nullptr);
            if (mciSendStringW(L"pause twiw_bgm", nullptr, 0, nullptr) == 0)
                state = State::Paused;
        }
        return;
    }

    mciSendStringW(L"setaudio twiw_bgm volume to 450", nullptr, 0, nullptr);
    if (state == State::Playing)
        return;
    if ((state == State::Paused && mciSendStringW(L"resume twiw_bgm", nullptr, 0, nullptr) == 0)
        || mciSendStringW(L"play twiw_bgm repeat", nullptr, 0, nullptr) == 0)
        state = State::Playing;
#endif
}

QString SoundEngine::bgmStatus(const QString &field) const
{
#ifdef Q_OS_WIN
    if (m_impl->control) {
        QString result;
        QMetaObject::invokeMethod(m_impl->control, [&] {
            const auto command = QStringLiteral("status twiw_bgm %1").arg(field);
            wchar_t value[32]{};
            const auto error = mciSendStringW(reinterpret_cast<LPCWSTR>(command.utf16()), value, 32, nullptr);
            if (!error)
                result = QString::fromWCharArray(value);
        }, Qt::BlockingQueuedConnection);
        return result;
    }
#else
    Q_UNUSED(field);
#endif
    return {};
}

void SoundEngine::closeBgm()
{
#ifdef Q_OS_WIN
    if (!hasExternalBgm())
        return;
    mciSendStringW(L"stop twiw_bgm", nullptr, 0, nullptr);
    mciSendStringW(L"close twiw_bgm", nullptr, 0, nullptr);
    m_hasBgm.store(false, std::memory_order_relaxed);
#endif
}

void SoundEngine::setMuted(bool muted)
{
    if (m_muted.exchange(muted, std::memory_order_relaxed) == muted)
        return;
#ifdef Q_OS_WIN
    if (m_impl->control) {
        QMetaObject::invokeMethod(m_impl->control, [this] { updateBgmState(); }, Qt::QueuedConnection);
    }
#endif
}

bool SoundEngine::selfTest()
{
    SoundEngine probe;
    for (int i = 0; i < cueCount; ++i) {
        if (probe.m_clips[i].size() < 200)
            return false;
        float peak = 0.0f;
        for (float s : probe.m_clips[i]) {
            if (!std::isfinite(s) || std::abs(s) > 1.0f)
                return false;
            peak = std::max(peak, std::abs(s));
        }
        if (peak < 0.05f)
            return false;
    }
    // Exercise mixer path cleanly without opening hardware.
    probe.m_enabled.store(true);
    for (int i = 0; i < cueCount; ++i)
        probe.play(static_cast<Cue>(i), (i % 2 == 0) ? -0.3 : 0.3);
    std::array<short, bufferFrames * 2> block{};
    probe.mixBlock(block.data(), bufferFrames);
    int nonZero = 0;
    for (short s : block) {
        if (std::abs(s) > sfxPcmPeak)
            return false;
        if (s != 0)
            ++nonZero;
    }
    probe.m_enabled.store(false);
    return nonZero > 32;
}
