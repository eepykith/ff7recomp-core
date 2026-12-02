// FF7_IOS_MOVIE_STILL: one frame of one of the player's own game movies (VP8 in AVI), decoded
// with the FFmpeg FFNx plays movies with, for the launcher's home screen art (HomeArt.swift).
// Nothing from the game ships with FF7Recomp: the still is made on the device from the player's
// copy and kept next to their game files.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
}
#include <cstdlib>
#include <cstring>

// RGBA pixels of the first frame at or after `seconds`, scaled to at most `max_width` wide
// (keeping the movie's shape). Returns 1 with *out (free with free()), *w and *h, else 0.
extern "C" int ff7_movie_still(const char *path, double seconds, int max_width,
                               unsigned char **out, int *w, int *h) {
    *out = nullptr;
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path, nullptr, nullptr) < 0) return 0;
    int ok = 0;
    AVCodecContext *ctx = nullptr;
    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    SwsContext *sws = nullptr;
    do {
        if (avformat_find_stream_info(fmt, nullptr) < 0) break;
        const int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (vs < 0) break;
        AVStream *st = fmt->streams[vs];
        const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec || !(ctx = avcodec_alloc_context3(codec))) break;
        if (avcodec_parameters_to_context(ctx, st->codecpar) < 0 || avcodec_open2(ctx, codec, nullptr) < 0) break;
        const int64_t target = (int64_t)(seconds / av_q2d(st->time_base));
        av_seek_frame(fmt, vs, target, AVSEEK_FLAG_BACKWARD);
        bool got = false;
        while (!got && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == vs && avcodec_send_packet(ctx, pkt) >= 0) {
                while (avcodec_receive_frame(ctx, frame) >= 0) {
                    const int64_t pts = frame->best_effort_timestamp;
                    if (pts == AV_NOPTS_VALUE || pts >= target) { got = true; break; }
                }
            }
            av_packet_unref(pkt);
        }
        if (!got || frame->width <= 0 || frame->height <= 0) break;
        int dw = frame->width, dh = frame->height;
        if (max_width > 0 && dw > max_width) { dh = (int)((int64_t)dh * max_width / dw); dw = max_width; }
        sws = sws_getContext(frame->width, frame->height, (AVPixelFormat)frame->format,
                             dw, dh, AV_PIX_FMT_RGBA, SWS_BICUBIC, nullptr, nullptr, nullptr);
        if (!sws) break;
        unsigned char *px = (unsigned char *)std::malloc((size_t)dw * dh * 4);
        if (!px) break;
        uint8_t *dst[4] = {px, nullptr, nullptr, nullptr};
        int stride[4] = {dw * 4, 0, 0, 0};
        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
        *out = px; *w = dw; *h = dh;
        ok = 1;
    } while (false);
    sws_freeContext(sws);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return ok;
}
