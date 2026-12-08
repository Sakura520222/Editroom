#include "loudness.h"

#include <errno.h>
#include <math.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

enum {
    PEAK_HALF = 8, PEAK_TAPS = PEAK_HALF * 2, PEAK_PHASES = 3,
    LOOKAHEAD = ER_LOUDNESS_RATE / 200,
    LATENCY = PEAK_HALF + LOOKAHEAD,
    MINIMUM_WINDOW = LOOKAHEAD + 2,
    METER_STEP = ER_LOUDNESS_RATE / 10,
    METER_BLOCK_STEPS = 4,
    IO_FRAMES = 4096,
};

G_STATIC_ASSERT(sizeof(float) == 4);

typedef struct {
    float left[2 * PEAK_TAPS], right[2 * PEAK_TAPS];
    guint head;
} TruePeak;

typedef struct { double z1, z2; } FilterState;
typedef struct { double b0, b1, b2, a1, a2; } Biquad;

typedef struct {
    TruePeak detector;
    FilterState shelf[ER_LOUDNESS_CHANNELS], high_pass[ER_LOUDNESS_CHANNELS];
    float peak, true_peak;
    double step_power, steps[METER_BLOCK_STEPS];
    guint step_samples, step_head, step_count;
    double *blocks;
    gsize block_count;
    double summed_blocks;
} Meter;

typedef struct { guint64 frame; float gain; } GainEntry;

typedef struct {
    TruePeak detector;
    GainEntry window[MINIMUM_WINDOW];
    guint window_head, window_count;
    guint64 frame;
    double held[LOOKAHEAD], held_sum, gain, release;
    guint held_head;
    float left[LATENCY], right[LATENCY], ceiling;
    guint delay_head;
} Limiter;

static float coefficients[PEAK_PHASES][PEAK_TAPS];
static gsize coefficients_ready;

static void init_coefficients(void)
{
    if (!g_once_init_enter(&coefficients_ready))
        return;
    for (guint phase = 0; phase < PEAK_PHASES; phase++) {
        double values[PEAK_TAPS], sum = 0;
        for (guint j = 0; j < PEAK_TAPS; j++) {
            const double x = (phase + 1) / 4.0 - ((double)j - (PEAK_HALF - 1));
            const double sinc = sin(G_PI * x) / (G_PI * x);
            values[j] = sinc * (0.5 + 0.5 * cos(G_PI * x / (PEAK_HALF + 0.5)));
            sum += values[j];
        }
        for (guint j = 0; j < PEAK_TAPS; j++)
            coefficients[phase][j] = (float)(values[j] / sum);
    }
    g_once_init_leave(&coefficients_ready, 1);
}

static float true_peak_push(TruePeak *peak, float left, float right)
{
    /* Mirror the ring so each interpolator reads a contiguous 16-tap window. */
    peak->left[peak->head] = peak->left[peak->head + PEAK_TAPS] = left;
    peak->right[peak->head] = peak->right[peak->head + PEAK_TAPS] = right;
    peak->head = (peak->head + 1) % PEAK_TAPS;
    const float *l = peak->left + peak->head, *r = peak->right + peak->head;
    float result = MAX(fabsf(l[PEAK_HALF - 1]), fabsf(r[PEAK_HALF - 1]));
    for (guint phase = 0; phase < PEAK_PHASES; phase++) {
        const float *c = coefficients[phase];
        float a = 0, b = 0;
        for (guint j = 0; j < PEAK_TAPS; j++) {
            a += c[j] * l[j];
            b += c[j] * r[j];
        }
        result = MAX(result, MAX(fabsf(a), fabsf(b)));
    }
    return result;
}

static double biquad_run(FilterState *state, const Biquad *filter, double x)
{
    double y = filter->b0 * x + state->z1;
    state->z1 = filter->b1 * x - filter->a1 * y + state->z2;
    state->z2 = filter->b2 * x - filter->a2 * y;
    return y;
}

static double power_lufs(double power)
{
    return -0.691 + 10 * log10(MAX(power, 1e-12));
}

static void meter_push(Meter *meter, float left, float right)
{
    static const Biquad shelf = {
        1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585
    };
    static const Biquad high_pass = {1, -2, 1, -1.99004745483398, 0.99007225036621};
    meter->peak = MAX(meter->peak, MAX(fabsf(left), fabsf(right)));
    float true_peak = true_peak_push(&meter->detector, left, right);
    meter->true_peak = MAX(meter->true_peak, true_peak);
    double x = biquad_run(meter->high_pass, &high_pass, biquad_run(meter->shelf, &shelf, left));
    double y = biquad_run(meter->high_pass + 1, &high_pass, biquad_run(meter->shelf + 1, &shelf, right));
    meter->step_power += x * x + y * y;
    if (++meter->step_samples < METER_STEP)
        return;
    meter->steps[meter->step_head] = meter->step_power / METER_STEP;
    meter->step_head = (meter->step_head + 1) % METER_BLOCK_STEPS;
    meter->step_samples = 0;
    meter->step_power = 0;
    if (meter->step_count < METER_BLOCK_STEPS)
        meter->step_count++;
    if (meter->step_count < METER_BLOCK_STEPS)
        return;

    double power = 0;
    for (guint i = 0; i < METER_BLOCK_STEPS; i++)
        power += meter->steps[(meter->step_head + i) % METER_BLOCK_STEPS];
    power /= METER_BLOCK_STEPS;
    if (power_lufs(power) > -70) {
        meter->blocks[meter->block_count++] = power;
        meter->summed_blocks += power;
    }
}

static double peak_db(float peak)
{
    return peak > 0 ? 20 * log10(peak) : -120;
}

static ErLoudnessResult meter_finish(Meter *meter)
{
    for (guint i = 0; i < PEAK_HALF; i++)
        meter_push(meter, 0, 0);

    ErLoudnessResult result = {.valid = FALSE, .lufs = -120, .peak_db = peak_db(meter->peak),
                               .true_peak_db = peak_db(MAX(meter->true_peak, meter->peak))};
    if (!meter->block_count)
        return result;

    const double gate = power_lufs(meter->summed_blocks / meter->block_count) - 10;
    double total = 0;
    gsize count = 0;
    for (gsize i = 0; i < meter->block_count; i++) {
        if (power_lufs(meter->blocks[i]) > gate) {
            total += meter->blocks[i];
            count++;
        }
    }
    if (count) {
        result.valid = TRUE;
        result.lufs = power_lufs(total / count);
    }
    return result;
}

static void limiter_init(Limiter *limiter, double ceiling_db)
{
    limiter->ceiling = (float)pow(10, ceiling_db / 20);
    limiter->gain = 1;
    limiter->release = exp(-1 / (0.08 * ER_LOUDNESS_RATE));
    limiter->held_sum = LOOKAHEAD;
    for (guint i = 0; i < LOOKAHEAD; i++)
        limiter->held[i] = 1;
}

static void limit_frame(Limiter *limiter, float *left, float *right)
{
    const float peak = true_peak_push(&limiter->detector, *left, *right);
    const float allowed = peak > limiter->ceiling ? limiter->ceiling / peak : 1;

    /* Maintain the minimum of the last LOOKAHEAD + 1 allowed gains. */
    while (limiter->window_count) {
        guint tail = (limiter->window_head + limiter->window_count - 1) % MINIMUM_WINDOW;
        if (limiter->window[tail].gain < allowed)
            break;
        limiter->window_count--;
    }
    guint next = (limiter->window_head + limiter->window_count) % MINIMUM_WINDOW;
    limiter->window[next] = (GainEntry){limiter->frame, allowed};
    limiter->window_count++;
    while (limiter->frame - limiter->window[limiter->window_head].frame > LOOKAHEAD) {
        limiter->window_head = (limiter->window_head + 1) % MINIMUM_WINDOW;
        limiter->window_count--;
    }
    limiter->frame++;

    double low = limiter->window[limiter->window_head].gain;
    limiter->held_sum += low - limiter->held[limiter->held_head];
    limiter->held[limiter->held_head] = low;
    limiter->held_head = (limiter->held_head + 1) % LOOKAHEAD;
    double target = MIN(1, limiter->held_sum / LOOKAHEAD);
    limiter->gain = target < limiter->gain ? target : target - (target - limiter->gain) * limiter->release;

    const guint head = limiter->delay_head;
    const float l = limiter->left[head], r = limiter->right[head], gain = (float)limiter->gain;
    limiter->left[head] = *left;
    limiter->right[head] = *right;
    limiter->delay_head = (head + 1) % LATENCY;
    *left = CLAMP(l * gain, -limiter->ceiling, limiter->ceiling);
    *right = CLAMP(r * gain, -limiter->ceiling, limiter->ceiling);
}

static gboolean file_error(const char *operation, GError **error)
{
    const int code = errno ? errno : EIO;
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code), "%s：%s", operation, g_strerror(code));
    return FALSE;
}

static gboolean process_block(float *pcm, guint frames, float gain, Limiter *limiter, Meter *meter,
                               FILE *output, guint *skip, GError **error)
{
    for (guint i = 0; i < frames; i++) {
        float *left = pcm + i * ER_LOUDNESS_CHANNELS, *right = left + 1;
        *left *= gain;
        *right *= gain;
        if (!isfinite(*left) || !isfinite(*right)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "响度处理收到无效的浮点采样。");
            return FALSE;
        }
        if (limiter)
            limit_frame(limiter, left, right);
    }

    guint start = MIN(*skip, frames);
    *skip -= start;
    if (meter) {
        for (guint i = start; i < frames; i++)
            meter_push(meter, pcm[i * ER_LOUDNESS_CHANNELS], pcm[i * ER_LOUDNESS_CHANNELS + 1]);
    }
    if (output && start < frames &&
        fwrite(pcm + start * ER_LOUDNESS_CHANNELS, sizeof(float) * ER_LOUDNESS_CHANNELS,
               frames - start, output) != frames - start)
        return file_error("无法写出响度处理后的音频", error);
    return TRUE;
}

static gboolean process_pcm(FILE *input, FILE *output, guint64 frames, double gain_db,
                             gboolean limit, double ceiling_db, GCancellable *cancellable,
                             ErLoudnessResult *result, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    clearerr(input);
    errno = 0;
    if (fseek(input, 0, SEEK_SET))
        return file_error("无法定位混音音频", error);

    init_coefficients();
    Meter meter = {0};
    g_autofree double *powers = NULL;
    if (result) {
        guint64 count = (frames + (limit && !output ? LATENCY : 0) + PEAK_HALF) / METER_STEP;
        if (count > G_MAXSIZE / sizeof(double) || (count && !(powers = g_try_new(double, (gsize)count)))) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "无法分配响度分析缓冲区。");
            return FALSE;
        }
        meter.blocks = powers;
    }

    Limiter limiter = {0};
    if (limit)
        limiter_init(&limiter, ceiling_db);
    const float gain = (float)pow(10, gain_db / 20);
    guint skip = limit && output ? LATENCY : 0;
    float pcm[IO_FRAMES * ER_LOUDNESS_CHANNELS];
    guint64 remaining = frames;
    while (remaining) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error))
            return FALSE;
        const guint count = (guint)MIN(remaining, IO_FRAMES);
        errno = 0;
        if (fread(pcm, sizeof(float) * ER_LOUDNESS_CHANNELS, count, input) != count) {
            if (ferror(input))
                return file_error("无法读取混音音频", error);
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PARTIAL_INPUT, "混音音频提前结束。");
            return FALSE;
        }
        if (!process_block(pcm, count, gain, limit ? &limiter : NULL, result ? &meter : NULL,
                           output, &skip, error))
            return FALSE;
        remaining -= count;
    }

    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (limit) {
        memset(pcm, 0, LATENCY * sizeof(float) * ER_LOUDNESS_CHANNELS);
        if (!process_block(pcm, LATENCY, 1, &limiter, result ? &meter : NULL, output, &skip, error))
            return FALSE;
    }
    if (output && fflush(output))
        return file_error("无法保存响度处理后的音频", error);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (result)
        *result = meter_finish(&meter);
    return TRUE;
}

gboolean er_loudness_measure(FILE *input, guint64 frames, GCancellable *cancellable,
                              ErLoudnessResult *result, GError **error)
{
    if (!input || frames > G_MAXUINT64 - LATENCY - PEAK_HALF) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "混音流或音频长度无效。");
        return FALSE;
    }
    ErLoudnessResult measured;
    return process_pcm(input, NULL, frames, 0, FALSE, 0, cancellable, result ? result : &measured, error);
}

typedef struct {
    Meter meter;
    gsize block_capacity;
    SwrContext *converter;
    enum AVSampleFormat format;
    float *samples;
    unsigned capacity;
} DecodedMeter;

static int measure_frame(DecodedMeter *reader, const AVFrame *frame)
{
    if (frame->nb_samples <= 0)
        return 0;
    if (frame->sample_rate != ER_LOUDNESS_RATE || frame->ch_layout.nb_channels != ER_LOUDNESS_CHANNELS)
        return AVERROR_INVALIDDATA;
    if (!reader->converter || reader->format != frame->format) {
        swr_free(&reader->converter);
        const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        reader->format = frame->format;
        int result = swr_alloc_set_opts2(&reader->converter, &stereo, AV_SAMPLE_FMT_FLT, ER_LOUDNESS_RATE,
                                         &stereo, reader->format, ER_LOUDNESS_RATE, 0, NULL);
        if (result >= 0)
            result = swr_init(reader->converter);
        if (result < 0)
            return result;
    }
    const int bytes = av_samples_get_buffer_size(NULL, ER_LOUDNESS_CHANNELS,
                                                 frame->nb_samples, AV_SAMPLE_FMT_FLT, 1);
    if (bytes < 0)
        return bytes;
    av_fast_malloc(&reader->samples, &reader->capacity, (size_t)bytes);
    if (!reader->samples)
        return AVERROR(ENOMEM);
    const gsize needed = reader->meter.block_count + (gsize)frame->nb_samples / METER_STEP + 3;
    if (needed > reader->block_capacity) {
        const gsize capacity = MAX(needed, MAX(reader->block_capacity * 2, 256));
        double *blocks = g_try_realloc_n(reader->meter.blocks, capacity, sizeof(double));
        if (!blocks)
            return AVERROR(ENOMEM);
        reader->block_capacity = capacity;
        reader->meter.blocks = blocks;
    }
    guint8 *output = (guint8 *)reader->samples;
    const int count = swr_convert(reader->converter, &output, frame->nb_samples,
                                  (const guint8 **)frame->extended_data, frame->nb_samples);
    if (count != frame->nb_samples)
        return count < 0 ? count : AVERROR_INVALIDDATA;
    for (int i = 0; i < count; i++) {
        const float left = reader->samples[2 * i], right = reader->samples[2 * i + 1];
        meter_push(&reader->meter, isfinite(left) ? left : 0, isfinite(right) ? right : 0);
    }
    return 0;
}

static int measure_packet(AVCodecContext *decoder, const AVPacket *packet, AVFrame *frame,
                          DecodedMeter *reader, GCancellable *cancellable)
{
    int result = avcodec_send_packet(decoder, packet);
    if (result < 0)
        return result;
    while ((result = avcodec_receive_frame(decoder, frame)) >= 0) {
        result = g_cancellable_is_cancelled(cancellable) ? AVERROR_EXIT : measure_frame(reader, frame);
        av_frame_unref(frame);
        if (result < 0)
            return result;
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? 0 : result;
}

static int measure_interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

gboolean er_loudness_measure_export(const char *path, GCancellable *cancellable,
                                     ErLoudnessResult *result, GError **error)
{
    *result = (ErLoudnessResult){0};
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    AVFormatContext *input = avformat_alloc_context();
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    AVDictionary *options = NULL;
    DecodedMeter reader = {0};
    int status = AVERROR(ENOMEM);
    if (!input || !packet || !frame)
        goto done;
    input->interrupt_callback = (AVIOInterruptCB){measure_interrupted, cancellable};
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    status = avformat_open_input(&input, path, NULL, &options);
    if (status >= 0)
        status = avformat_find_stream_info(input, NULL);
    if (status < 0)
        goto done;
    const AVCodec *codec = NULL;
    const int track = av_find_best_stream(input, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (track < 0) {
        status = track;
        goto done;
    }
    decoder = avcodec_alloc_context3(codec);
    status = decoder ? avcodec_parameters_to_context(decoder, input->streams[track]->codecpar)
                     : AVERROR(ENOMEM);
    if (status >= 0) {
        decoder->pkt_timebase = input->streams[track]->time_base;
        status = avcodec_open2(decoder, codec, NULL);
    }
    if (status < 0)
        goto done;

    init_coefficients();
    while ((status = av_read_frame(input, packet)) >= 0) {
        if (packet->stream_index == track)
            status = measure_packet(decoder, packet, frame, &reader, cancellable);
        av_packet_unref(packet);
        if (status < 0)
            goto done;
    }
    if (status == AVERROR_EOF)
        status = measure_packet(decoder, NULL, frame, &reader, cancellable);
    if (status >= 0 && reader.block_capacity)
        *result = meter_finish(&reader.meter);

done:
    g_free(reader.meter.blocks);
    swr_free(&reader.converter);
    av_free(reader.samples);
    av_dict_free(&options);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&input);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (status < 0) {
        char detail[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(status, detail, sizeof(detail));
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法测量导出音频的响度：%s", detail);
        return FALSE;
    }
    return TRUE;
}

gboolean er_loudness_normalize(FILE *input, FILE *output, guint64 frames, double target_lufs,
                                double ceiling_dbtp, GCancellable *cancellable,
                                ErLoudnessResult *result, GError **error)
{
    if (!output || output == input || !isfinite(target_lufs) || target_lufs < -40 || target_lufs > -5 ||
        !isfinite(ceiling_dbtp) || ceiling_dbtp > 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "目标响度、真峰值或输出流无效。");
        return FALSE;
    }
    ErLoudnessResult original;
    if (!er_loudness_measure(input, frames, cancellable, &original, error))
        return FALSE;
    double gain_db = original.valid ? MIN(target_lufs - original.lufs, 40) : 0;
    gboolean limit = original.valid && original.true_peak_db + gain_db > ceiling_dbtp;
    if (limit) {
        for (guint i = 0; i < 4; i++) {
            ErLoudnessResult limited;
            if (!process_pcm(input, NULL, frames, gain_db, TRUE, ceiling_dbtp, cancellable, &limited, error))
                return FALSE;
            if (!limited.valid)
                break;
            double shortfall = target_lufs - limited.lufs;
            gain_db = MIN(gain_db + shortfall, 40);
            if (fabs(shortfall) < 0.1)
                break;
        }
    }
    return process_pcm(input, output, frames, gain_db, limit, ceiling_dbtp, cancellable, result, error);
}

