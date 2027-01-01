// The app's video encoder in a browser: WebCodecs, in page/video.js. Called on the recorder's thread, which may wait.
#include "../../src/VideoEncoder.h"
#include <emscripten/threading.h>
#include <atomic>

extern "C" {
int web_video_open(int w, int h, double fps, int kbps, int rate, int audioKbps, std::atomic<int> *state);
int web_video_write(int id, const uint8_t *y, const uint8_t *uv, int index);
int web_video_sound(int id, const float *lr, int frames);
void web_video_close(int id, const char *path);
void web_video_error(int id, char *out, int cap);
}

namespace
{
class WebEncoder final : public VideoEncoder
{
public:
    bool open(const VideoEncoderConfig &c, int kbps)
    {
        name_ = "browser H.264";
        path_ = c.path;
        audioRate_ = c.audioRate;
        id_ = web_video_open(c.width, c.height, c.fps, kbps, c.audioRate, c.audioKbps, &state_);
        return until(1);
    }
    ~WebEncoder() override { close(); }
    bool write(const uint8_t *y, const uint8_t *uv, int64_t index) override
    {
        int waiting = web_video_write(id_, y, uv, (int)index);
        // (each frame held is one more copy: a slow encoder holds the recorder up, not the memory)
        if (waiting > 8) emscripten_thread_sleep(5.0 * (waiting - 8));
        return waiting >= 0 && state_ >= 0 ? true : failed();
    }
    bool writeAudio(const float *lr, uint32_t frames) override
    {
        return web_video_sound(id_, lr, (int)frames) >= 0 ? true : failed();
    }
    bool close() override
    {
        if (closed_) return state_ == 2;
        closed_ = true;
        if (state_ != 1) return false;
        web_video_close(id_, path_.c_str());
        return until(2);
    }

private:
    bool until(int s)
    {
        while (state_ >= 0 && state_ != s) emscripten_thread_sleep(2.0);
        return state_ == s ? true : failed();
    }
    bool failed()
    {
        char b[256];
        web_video_error(id_, b, sizeof b);
        err_ = b;
        return false;
    }
    std::string path_;
    std::atomic<int> state_{0};
    int id_ = -1;
    bool closed_ = false;
};
}

std::unique_ptr<VideoEncoder> openWebVideoEncoder(const VideoEncoderConfig &cfg, int kbps, std::string &err)
{
    auto e = std::make_unique<WebEncoder>();
    if (e->open(cfg, kbps)) return e;
    err = e->error();
    return nullptr;
}
