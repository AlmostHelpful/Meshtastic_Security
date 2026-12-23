#include "configuration.h"

#if defined(HAS_I2S) && MESHTASTIC_CHANNEL_NOTIFY
#include "main.h"

#if AUDIO_THREAD_FILES
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include <strings.h>
// libmad's config.h defines generic macros (NDEBUG, VERSION, stack), so this file keeps them away from the rest of the firmware
#include <AudioFileSourceSD.h>
#include <AudioGeneratorMP3.h>
#include <AudioGeneratorWAV.h>
#include <SD.h>

bool ChannelNotify::ensureAudioDirectoryLocked()
{
    if (!SD.exists(AUDIO_DIR) && !SD.mkdir(AUDIO_DIR)) {
        LOG_WARN("Cannot create SD audio directory %s", AUDIO_DIR);
        return false;
    }

    File dir = SD.open(AUDIO_DIR);
    if (!dir || !dir.isDirectory()) {
        LOG_WARN("Cannot open SD audio directory %s", AUDIO_DIR);
        return false;
    }
    dir.close();
    return true;
}

namespace
{
// The card shares its SPI bus with the radio, so every access to the file takes the SPI lock.
class LockedSdSource : public AudioFileSourceSD
{
  public:
    explicit LockedSdSource(const char *path)
    {
        concurrency::LockGuard guard(spiLock);
        AudioFileSourceSD::open(path);
    }
    ~LockedSdSource() override { close(); }

    uint32_t read(void *data, uint32_t len) override
    {
        concurrency::LockGuard guard(spiLock);
        return AudioFileSourceSD::read(data, len);
    }
    bool seek(int32_t pos, int dir) override
    {
        concurrency::LockGuard guard(spiLock);
        return AudioFileSourceSD::seek(pos, dir);
    }
    bool close() override
    {
        concurrency::LockGuard guard(spiLock);
        return AudioFileSourceSD::close();
    }
    uint32_t getSize() override
    {
        concurrency::LockGuard guard(spiLock);
        return AudioFileSourceSD::getSize();
    }
    uint32_t getPos() override
    {
        concurrency::LockGuard guard(spiLock);
        return AudioFileSourceSD::getPos();
    }
};
} // namespace

bool AudioThread::beginFile(const char *path)
{
    stopFile();
    if (i2sRtttl != nullptr) {
        i2sRtttl->stop();
        i2sRtttl = nullptr;
    }
    rtttlFile = nullptr;

    std::unique_ptr<LockedSdSource> source(new LockedSdSource(path));
    if (!source->isOpen()) {
        return false;
    }

    std::unique_ptr<AudioGenerator> generator;
    const char *ext = strrchr(path, '.');
    if (ext != nullptr && strcasecmp(ext, ".mp3") == 0) {
        generator.reset(new AudioGeneratorMP3());
    } else {
        AudioGeneratorWAV *wav = new AudioGeneratorWAV();
        wav->SetBufferSize(1024);
        generator.reset(wav);
    }

    ampEnable(true);
    setCPUFast(true);
    if (!generator->begin(source.get(), audioOut.get())) {
        audioOut->stop();
        setCPUFast(false);
        ampEnable(false);
        return false;
    }
    playLeadIn();
    fileSource = std::move(source);
    fileGenerator = std::move(generator);
    return true;
}
#endif
#endif
