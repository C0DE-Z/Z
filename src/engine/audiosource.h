#ifndef AUDIOSOURCE_H
#define AUDIOSOURCE_H

#include <cstdint>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct SwrContext;
struct AVPacket;
struct AVFrame;

// Streaming decoder for the first audio stream of a media file, converted to
// interleaved stereo float at `outputRate` (any input rate, sample format or
// channel layout; multichannel is downmixed by libswresample). Used by the
// playback mixer thread; never from the real-time audio callback.
class AudioSourceReader {
public:
    AudioSourceReader() = default;
    ~AudioSourceReader();
    AudioSourceReader(const AudioSourceReader&) = delete;
    AudioSourceReader& operator=(const AudioSourceReader&) = delete;

    // False when the file can't be opened or has no decodable audio stream
    // (error() says which). A reader that failed stays silent.
    bool open(const std::string& path, int outputRate);
    bool isOpen() const { return formatCtx != nullptr; }
    const std::string& error() const { return lastError; }
    int sourceSampleRate() const { return inputRate; }
    int sourceChannels() const { return inputChannels; }
    double durationSeconds() const { return duration; }

    // Positions the reader so the next read() starts at `seconds` (source
    // time), sample-accurately: seeks to the preceding packet, then discards.
    bool seek(double seconds);
    // Writes `frames` stereo frames (2 * frames floats). Past the end of the
    // stream the remainder is silence. Returns the number of decoded frames.
    int read(float* stereoOut, int frames);
    // Source position (in output-rate frames) of the next frame read() returns.
    int64_t positionFrames() const { return nextFrame; }

private:
    bool decodeMore();
    void appendConverted(const AVFrame* decoded);
    void close();

    AVFormatContext* formatCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    SwrContext* swrCtx = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    int streamIndex = -1;
    int outRate = 48000;
    int inputRate = 0;
    int inputChannels = 0;
    double duration = 0.0;
    bool endOfStream = false;
    // Converted samples not yet returned, from fifoRead onward.
    std::vector<float> fifo;
    size_t fifoRead = 0;
    // Output-rate frame index of fifo[fifoRead]; discard before discardBefore.
    int64_t fifoFrame = 0;
    int64_t discardBefore = 0;
    int64_t nextFrame = 0;
    bool fifoPositionKnown = false;
    std::string lastError;
};

#endif
