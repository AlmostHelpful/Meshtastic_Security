#pragma once
#include "PowerFSM.h"
#include "SPILock.h"
#include "UptimeClock.h"
#include "concurrency/OSThread.h"
#include "configuration.h"
#include "main.h"
#include "mesh/Throttle.h"
#include "sleep.h"
#include <memory>
#if MESHTASTIC_CHANNEL_NOTIFY
#include "modules/ChannelNotify.h"
#endif

#ifdef HAS_I2S
#include <AudioFileSourcePROGMEM.h>
#include <AudioGeneratorRTTTL.h>
#include <AudioOutputI2S.h>
#include <ESP8266SAM.h>
#if MESHTASTIC_CHANNEL_NOTIFY && CHANNEL_NOTIFY_SD_FILES
#define AUDIO_THREAD_FILES 1
#include <AudioFileSource.h>
#include <AudioGenerator.h>
#else
#define AUDIO_THREAD_FILES 0
#endif

// A board with an I2S amplifier opts in by defining AUDIO_AMP_ENABLE(on) in its variant.h to power the
// amp on/off around playback (e.g. an enable pin on an I/O expander). The includes below expose the
// expander instances (io / mcpIoExpander) those macros typically reference.
#ifdef USE_PCA95X5
#include PCA95X5_INC
extern PCA95X5_CLS io;
#endif

#ifdef USE_MCP23017
#include "platform/esp32/ExtensionIOMCP23017.h"
#endif

#define AUDIO_THREAD_INTERVAL_MS 100

#ifndef AUDIO_OUTPUT_GAIN
#define AUDIO_OUTPUT_GAIN 0.2f
#endif

#if AUDIO_THREAD_FILES
// Recordings sit near full scale, unlike the RTTTL square wave AUDIO_OUTPUT_GAIN is tuned for, so they start at unity.
#ifndef AUDIO_FILE_GAIN
#define AUDIO_FILE_GAIN 1.0f
#endif
#endif

class AudioThread : public concurrency::OSThread
{
  public:
    AudioThread() : OSThread("Audio") { initOutput(); }

    void beginRttl(const void *data, uint32_t len)
    {
#if AUDIO_THREAD_FILES
        stopFile();
#endif
        ampEnable(true);
        setCPUFast(true);
        rtttlFile = std::unique_ptr<AudioFileSourcePROGMEM>(new AudioFileSourcePROGMEM(data, len));
        i2sRtttl = std::unique_ptr<AudioGeneratorRTTTL>(new AudioGeneratorRTTTL());
#ifdef AUDIO_RTTTL_SAMPLE_RATE
        i2sRtttl->SetRate(AUDIO_RTTTL_SAMPLE_RATE);
#endif
        if (i2sRtttl->begin(rtttlFile.get(), audioOut.get()))
            playLeadIn();
    }

#if AUDIO_THREAD_FILES
    // Plays a .wav or .mp3 from the SD card (AudioFiles.cpp). Leaves nothing running and returns false if it can't be
    // opened or decoded.
    bool beginFile(const char *path);
#endif

    // Also handles actually playing the RTTTL, needs to be called in loop
    bool isPlaying()
    {
        if (i2sRtttl != nullptr) {
            return i2sRtttl->isRunning() && i2sRtttl->loop();
        }
#if AUDIO_THREAD_FILES
        if (fileGenerator != nullptr) {
            if (fileGenerator->isRunning() && fileGenerator->loop()) {
                return true;
            }
            stopFile(); // the MP3 decoder doesn't release anything on its own at the end of the file
            return false;
        }
#endif
        return false;
    }

    void stop()
    {
        if (i2sRtttl != nullptr) {
            i2sRtttl->stop();
            i2sRtttl = nullptr;
        }

        rtttlFile = nullptr;
#if AUDIO_THREAD_FILES
        stopFile();
#endif

#if MESHTASTIC_CHANNEL_NOTIFY
        setGain(AUDIO_OUTPUT_GAIN);
#endif
        setCPUFast(false);
        ampEnable(false);
    }

#if MESHTASTIC_CHANNEL_NOTIFY
    // A channel's volume applies to its own sound; stop() puts the stock gain back for everything else.
    void setGain(float gain)
    {
        if (audioOut != nullptr)
            audioOut->SetGain(gain);
    }
#endif

    void readAloud(const char *text)
    {
#if AUDIO_THREAD_FILES
        stopFile();
#endif
        if (i2sRtttl != nullptr) {
            i2sRtttl->stop();
            i2sRtttl = nullptr;
        }

        ampEnable(true);
        if (audioOut->begin())
            playLeadIn();
        auto sam = std::unique_ptr<ESP8266SAM>(new ESP8266SAM);
        sam->Say(audioOut.get(), text);
        setCPUFast(false);
        audioOut->stop();
        ampEnable(false);
    }

  protected:
    int32_t runOnce() override
    {
        canSleep = true; // Assume we should not keep the board awake

        // if (i2sRtttl != nullptr && i2sRtttl->isRunning()) {
        //     i2sRtttl->loop();
        // }
        return AUDIO_THREAD_INTERVAL_MS;
    }

  private:
    // Amps like the NS4150 need time to leave shutdown, longer when the enable is an I/O expander write.
    // Without a variant's AUDIO_AMP_SETTLE_MS the short system tones are over before any audio gets out.
    static void ampEnable(bool on)
    {
#ifdef AUDIO_AMP_ENABLE
        AUDIO_AMP_ENABLE(on);
#ifdef AUDIO_AMP_SETTLE_MS
        if (on)
            delay(AUDIO_AMP_SETTLE_MS);
#endif
#else
        (void)on;
#endif
    }

    // A codec that swallows its first frames after power-up defines AUDIO_TAKE_LEAD_IN_MS() (consume-once).
    void playLeadIn()
    {
#ifdef AUDIO_TAKE_LEAD_IN_MS
        const uint32_t leadInMs = AUDIO_TAKE_LEAD_IN_MS();
        if (!leadInMs)
            return;
        const uint32_t until = Time::timerEndsAtMillis(leadInMs);
        int16_t silence[2] = {0, 0};
        while (!Throttle::deadlinePassed(until)) {
            if (!audioOut->ConsumeSample(silence))
                delay(1);
        }
#endif
    }

    void initOutput()
    {
#if AUDIO_THREAD_FILES
        // The main loop feeds files, so give it twice the stock buffering between its turns.
        audioOut = std::unique_ptr<AudioOutputI2S>(new AudioOutputI2S(1, AudioOutputI2S::EXTERNAL_I2S, 16));
#else
        audioOut = std::unique_ptr<AudioOutputI2S>(new AudioOutputI2S(1, AudioOutputI2S::EXTERNAL_I2S));
#endif
        audioOut->SetPinout(DAC_I2S_BCK, DAC_I2S_WS, DAC_I2S_DOUT, DAC_I2S_MCLK);
        audioOut->SetGain(AUDIO_OUTPUT_GAIN);
    };

#if AUDIO_THREAD_FILES
    void stopFile()
    {
        if (fileGenerator != nullptr) {
            fileGenerator->stop();
            fileGenerator = nullptr;
        }
        fileSource = nullptr;
    }
#endif

    std::unique_ptr<AudioGeneratorRTTTL> i2sRtttl = nullptr;
    std::unique_ptr<AudioOutputI2S> audioOut = nullptr;

    std::unique_ptr<AudioFileSourcePROGMEM> rtttlFile = nullptr;
#if AUDIO_THREAD_FILES
    std::unique_ptr<AudioGenerator> fileGenerator = nullptr;
    std::unique_ptr<AudioFileSource> fileSource = nullptr;
#endif
};

#endif
