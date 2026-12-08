#include "audio_retime.h"
#include "clip_time.h"

#include <framework/mlt_audio.h>
#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    PCM_RATE = 48000,
    PCM_CHANNELS = 2,
    BLOCK_SAMPLES = PCM_RATE,
    BLEND_SAMPLES = PCM_RATE / 50,
    ALIGN_SAMPLES = PCM_RATE / 160,
    WARMUP_SAMPLES = PCM_RATE / 10,
    FEED_SAMPLES = 4096,
    RAMP_HOP = PCM_RATE / 50,
    RAMP_SEARCH = PCM_RATE / 80,
    RAMP_STRIDE = 4,
};

typedef struct {
    gint64 index, first, end;
    guint64 last_used;
    float *pcm;
    int shift;
    gboolean shift_known;
} AudioBlock;

typedef struct {
    mlt_producer source;
    float fps;
    double speed;
    gint64 source_samples, warped_samples;
    gint64 offset_samples;
    ErClip clock;
    gboolean reversed;
    gboolean logged_failure;
    guint64 tick;
    GMutex lock;
    AudioBlock blocks[3];
} AudioRetime;

typedef struct {
    AVFilterGraph *graph;
    AVFilterContext *source, *sink;
    AVFrame *input, *output;
} TempoPipe;

static void tempo_pipe_clear(TempoPipe *pipe)
{
    av_frame_free(&pipe->output);
    av_frame_free(&pipe->input);
    avfilter_graph_free(&pipe->graph);
}

static gboolean tempo_pipe_init(TempoPipe *pipe, double speed)
{
    const AVFilter *in = avfilter_get_by_name("abuffer");
    const AVFilter *tempo = avfilter_get_by_name("atempo");
    const AVFilter *out = avfilter_get_by_name("abuffersink");
    if (!in || !tempo || !out)
        return FALSE;
    pipe->graph = avfilter_graph_alloc();
    pipe->input = av_frame_alloc();
    pipe->output = av_frame_alloc();
    if (!pipe->graph || !pipe->input || !pipe->output)
        return FALSE;
    pipe->graph->nb_threads = 1;
    if (avfilter_graph_create_filter(&pipe->source, in, "source",
            "time_base=1/48000:sample_rate=48000:sample_fmt=flt:channel_layout=stereo", NULL, pipe->graph) < 0)
        return FALSE;
    AVFilterContext *previous = pipe->source;
    for (int step = 0; fabs(speed - 1) > 1e-10; step++) {
        double factor = CLAMP(speed, 0.5, 2);
        char name[24], setting[G_ASCII_DTOSTR_BUF_SIZE];
        g_snprintf(name, sizeof name, "tempo%d", step);
        g_ascii_dtostr(setting, sizeof setting, factor);
        AVFilterContext *filter = NULL;
        if (avfilter_graph_create_filter(&filter, tempo, name, setting, NULL, pipe->graph) < 0 ||
            avfilter_link(previous, 0, filter, 0) < 0)
            return FALSE;
        previous = filter;
        speed /= factor;
    }
    if (avfilter_graph_create_filter(&pipe->sink, out, "sink", NULL, NULL, pipe->graph) < 0 ||
        avfilter_link(previous, 0, pipe->sink, 0) < 0 || avfilter_graph_config(pipe->graph, NULL) < 0)
        return FALSE;
    pipe->input->sample_rate = PCM_RATE;
    pipe->input->format = AV_SAMPLE_FMT_FLT;
    pipe->input->nb_samples = FEED_SAMPLES;
    av_channel_layout_default(&pipe->input->ch_layout, PCM_CHANNELS);
    return av_frame_get_buffer(pipe->input, 0) >= 0;
}

static gboolean drain_tempo(TempoPipe *pipe, float *output, gint64 first, gint64 end, gint64 *position)
{
    int result;
    while ((result = av_buffersink_get_frame(pipe->sink, pipe->output)) >= 0) {
        const AVFrame *frame = pipe->output;
        if (frame->format != AV_SAMPLE_FMT_FLT || frame->ch_layout.nb_channels != PCM_CHANNELS ||
            frame->sample_rate != PCM_RATE)
            return FALSE;
        gint64 lo = MAX(*position, first), hi = MIN(*position + frame->nb_samples, end);
        if (hi > lo)
            memcpy(output + (lo - first) * PCM_CHANNELS,
                (const float *)frame->data[0] + (lo - *position) * PCM_CHANNELS,
                (hi - lo) * PCM_CHANNELS * sizeof(float));
        *position += frame->nb_samples;
        av_frame_unref(pipe->output);
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF;
}

static gboolean stretch_audio(double speed, const float *input, gint64 input_count,
                               float *output, gint64 skip, gint64 output_count)
{
    TempoPipe pipe = {0};
    gboolean ok = tempo_pipe_init(&pipe, speed);
    gint64 produced = 0;
    for (gint64 offset = 0; ok && offset < input_count; ) {
        ok = av_frame_make_writable(pipe.input) >= 0;
        if (!ok)
            break;
        int count = (int)MIN(FEED_SAMPLES, input_count - offset);
        pipe.input->nb_samples = count;
        pipe.input->pts = offset;
        memcpy(pipe.input->data[0], input + offset * PCM_CHANNELS, count * PCM_CHANNELS * sizeof(float));
        ok = av_buffersrc_add_frame_flags(pipe.source, pipe.input, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0 &&
             drain_tempo(&pipe, output, skip, skip + output_count, &produced);
        offset += count;
    }
    if (ok)
        ok = av_buffersrc_add_frame_flags(pipe.source, NULL, 0) >= 0 &&
             drain_tempo(&pipe, output, skip, skip + output_count, &produced);
    tempo_pipe_clear(&pipe);
    return ok;
}

static gint64 samples_at(AudioRetime *state, gint64 frame)
{
    return mlt_audio_calculate_samples_to_position(state->fps, PCM_RATE, frame);
}

static gboolean decode_window(AudioRetime *state, gint64 first, gint64 end, float *pcm)
{
    gint64 lo = MAX(first, 0), hi = MIN(end, state->source_samples);
    if (lo >= hi)
        return TRUE;
    gint64 frame_number = (gint64)floor(lo * (double)state->fps / PCM_RATE);
    while (frame_number > 0 && samples_at(state, frame_number) > lo)
        frame_number--;
    while (samples_at(state, frame_number + 1) <= lo)
        frame_number++;
    if (frame_number >= mlt_producer_get_length(state->source))
        return TRUE;
    /* An earlier window can hit EOF and MLT pauses the source there. */
    mlt_producer_set_speed(state->source, 1.0);
    mlt_producer_seek(state->source, frame_number);
    while (samples_at(state, frame_number) < hi) {
        gint64 start = samples_at(state, frame_number);
        int expected = (int)(samples_at(state, frame_number + 1) - start);
        if (frame_number >= mlt_producer_get_length(state->source))
            break; /* Silence after the audio stream ends, even for a longer visual asset. */
        mlt_frame frame = NULL;
        int result = mlt_service_get_frame(MLT_PRODUCER_SERVICE(state->source), &frame, 0);
        if (result || !frame) {
            if (frame)
                mlt_frame_close(frame);
            return FALSE;
        }
        void *buffer = NULL;
        int frequency = PCM_RATE, channels = PCM_CHANNELS, samples = expected;
        mlt_audio_format format = mlt_audio_f32le;
        result = mlt_frame_get_audio(frame, &buffer, &format, &frequency, &channels, &samples);
        if (result || !buffer || format != mlt_audio_f32le || frequency != PCM_RATE || channels != PCM_CHANNELS) {
            mlt_frame_close(frame);
            return FALSE;
        }
        gint64 begin = MAX(lo, start), stop = MIN(hi, start + MIN(samples, expected));
        if (stop > begin)
            memcpy(pcm + (begin - first) * PCM_CHANNELS,
                (const float *)buffer + (begin - start) * PCM_CHANNELS,
                (stop - begin) * PCM_CHANNELS * sizeof(float));
        mlt_frame_close(frame);
        frame_number++;
    }
    return TRUE;
}

static float *read_oriented(AudioRetime *state, gint64 first, gint64 end)
{
    gint64 input_count = end - first;
    g_autofree float *input = g_try_new0(float, (gsize)input_count * PCM_CHANNELS);
    if (!input)
        return NULL;
    gint64 source_first = state->reversed ? state->source_samples - end : first;
    if (!decode_window(state, source_first, source_first + input_count, input))
        return NULL;
    if (state->reversed) {
        for (gint64 left = 0, right = input_count - 1; left < right; left++, right--) {
            for (int channel = 0; channel < PCM_CHANNELS; channel++) {
                float temp = input[left * PCM_CHANNELS + channel];
                input[left * PCM_CHANNELS + channel] = input[right * PCM_CHANNELS + channel];
                input[right * PCM_CHANNELS + channel] = temp;
            }
        }
    }
    return g_steal_pointer(&input);
}

static gint64 ramp_input_at(const AudioRetime *state, gint64 sample)
{
    return llround(er_clip_source_time(&state->clock, sample / (double)PCM_RATE) * PCM_RATE);
}

/* Compare the already selected grain's tail with nearby starts for the next
 * grain. Both channels move together. The small offset never changes the clock
 * anchor for later grains, so a transient cannot cause cumulative drift. */
static int ramp_grain_shift(const float *reference, const float *target)
{
    double reference_energy = 0;
    for (int i = 0; i < RAMP_HOP * PCM_CHANNELS; i += RAMP_STRIDE * PCM_CHANNELS) {
        reference_energy += reference[i] * reference[i] + reference[i + 1] * reference[i + 1];
    }
    if (reference_energy < 1e-8)
        return 0;

    int shift = 0;
    double best = 0;
    for (int offset = -RAMP_SEARCH; offset <= RAMP_SEARCH; offset += RAMP_STRIDE) {
        const float *candidate = target + offset * PCM_CHANNELS;
        double dot = 0, energy = 0;
        for (int i = 0; i < RAMP_HOP * PCM_CHANNELS; i += RAMP_STRIDE * PCM_CHANNELS) {
            dot += reference[i] * candidate[i] + reference[i + 1] * candidate[i + 1];
            energy += candidate[i] * candidate[i] + candidate[i + 1] * candidate[i + 1];
        }
        if (energy < 1e-8)
            continue;
        double score = dot / sqrt(reference_energy * energy) - 0.01 * abs(offset) / RAMP_SEARCH;
        if (score > best) {
            best = score;
            shift = offset;
        }
    }
    return shift;
}

static gboolean ramp_block(AudioRetime *state, float *output, gint64 first, gint64 end)
{
    gint64 start = MAX(0, first - WARMUP_SAMPLES) / RAMP_HOP * RAMP_HOP;
    gint64 last = (end - 1) / RAMP_HOP * RAMP_HOP;
    gint64 input_first = ramp_input_at(state, start) - RAMP_SEARCH;
    gint64 input_end = ramp_input_at(state, last) + RAMP_SEARCH + 2 * RAMP_HOP;
    g_autofree float *input = read_oriented(state, input_first, input_end);
    if (!input)
        return FALSE;

    const float *previous = NULL;
    for (gint64 at = start; at <= last; at += RAMP_HOP) {
        const float *grain = input + (ramp_input_at(state, at) - input_first) * PCM_CHANNELS;
        if (previous)
            grain += ramp_grain_shift(previous, grain) * PCM_CHANNELS;
        int lo = (int)MAX(0, first - at), hi = (int)MIN(RAMP_HOP, end - at);
        for (int i = lo; i < hi; i++) {
            float mix = (float)i / RAMP_HOP;
            for (int channel = 0; channel < PCM_CHANNELS; channel++) {
                int sample = i * PCM_CHANNELS + channel;
                float value = grain[sample];
                if (previous)
                    value = previous[sample] + mix * (value - previous[sample]);
                output[(at + i - first) * PCM_CHANNELS + channel] = value;
            }
        }
        previous = grain + RAMP_HOP * PCM_CHANNELS;
    }
    return TRUE;
}

static gboolean scalar_block(AudioRetime *state, float *output, gint64 first, gint64 end)
{
    gint64 preroll = MAX(0, first - WARMUP_SAMPLES);
    gint64 input_first = llround(preroll * state->speed);
    gint64 input_end = llround((end + WARMUP_SAMPLES) * state->speed);
    g_autofree float *input = read_oriented(state, input_first, input_end);
    return input && stretch_audio(state->speed, input, input_end - input_first,
                                 output, first - preroll, end - first);
}

static gboolean prepare_block(AudioRetime *state, AudioBlock *block, gint64 index)
{
    int overlap = BLEND_SAMPLES + ALIGN_SAMPLES + 1;
    gint64 first = MAX(0, index * BLOCK_SAMPLES - overlap);
    gint64 end = MIN(state->warped_samples, (index + 1) * BLOCK_SAMPLES + overlap);
    g_autofree float *output = g_try_new0(float, (gsize)(end - first) * PCM_CHANNELS);
    if (!output)
        return FALSE;
    gboolean ok = state->clock.has_ramp ? ramp_block(state, output, first, end)
                                       : scalar_block(state, output, first, end);
    if (!ok)
        return FALSE;
    g_free(block->pcm);
    *block = (AudioBlock){.index = index, .first = first, .end = end,
                          .last_used = ++state->tick, .pcm = g_steal_pointer(&output)};
    return TRUE;
}

static AudioBlock *get_block(AudioRetime *state, gint64 index)
{
    AudioBlock *oldest = &state->blocks[0];
    for (guint i = 0; i < G_N_ELEMENTS(state->blocks); i++) {
        AudioBlock *block = &state->blocks[i];
        if (block->pcm && block->index == index) {
            block->last_used = ++state->tick;
            return block;
        }
        if (block->last_used < oldest->last_used)
            oldest = block;
    }
    return prepare_block(state, oldest, index) ? oldest : NULL;
}

/* Independent WSOLA windows can end on opposite phases of a steady tone.
 * Align the short shared region before fading between them. */
static int blend_shift(const AudioBlock *left, AudioBlock *right, gint64 boundary)
{
    if (right->shift_known)
        return right->shift;
    gint64 begin = MAX(boundary - BLEND_SAMPLES / 2, MAX(right->first, left->first + ALIGN_SAMPLES));
    gint64 end = MIN(boundary + BLEND_SAMPLES / 2, MIN(right->end, left->end - ALIGN_SAMPLES));
    double best = 0.0;
    for (int shift = -ALIGN_SAMPLES; shift <= ALIGN_SAMPLES; shift++) {
        double product = 0.0, energy_a = 0.0, energy_b = 0.0;
        for (gint64 i = begin; i < end; i += 4) {
            const float *a = left->pcm + (i + shift - left->first) * PCM_CHANNELS;
            const float *b = right->pcm + (i - right->first) * PCM_CHANNELS;
            for (int channel = 0; channel < PCM_CHANNELS; channel++) {
                product += a[channel] * b[channel];
                energy_a += a[channel] * a[channel];
                energy_b += b[channel] * b[channel];
            }
        }
        if (energy_a < 1e-8 || energy_b < 1e-8)
            continue;
        double score = product / sqrt(energy_a * energy_b) - 0.001 * fabs((double)shift) / ALIGN_SAMPLES;
        if (score > best) {
            best = score;
            right->shift = shift;
        }
    }
    right->shift_known = TRUE;
    return right->shift;
}

static void blend_blocks(const AudioBlock *left, AudioBlock *right, float *out,
                         gint64 first, gint64 count, gint64 mix_start)
{
    int shift = blend_shift(left, right, mix_start + BLEND_SAMPLES);
    for (gint64 i = 0; i < count; i++) {
        gint64 at = first + i;
        float mix = (float)(at - mix_start) / (2 * BLEND_SAMPLES);
        /* Start at the exact old position, then converge smoothly on the
         * new phase before the two signals reach equal amplitude. */
        float phase = MIN(1.f, mix * 3.f);
        float offset = shift * phase * phase * (3.f - 2.f * phase);
        int offset_floor = (int)floorf(offset);
        float fraction = offset - offset_floor;
        gint64 pos_a = CLAMP(at + offset_floor, left->first, left->end - 1);
        gint64 pos_b = CLAMP(at + offset_floor + 1, left->first, left->end - 1);
        const float *a = left->pcm + (pos_a - left->first) * PCM_CHANNELS;
        const float *b = left->pcm + (pos_b - left->first) * PCM_CHANNELS;
        const float *next = right->pcm + (at - right->first) * PCM_CHANNELS;
        for (int channel = 0; channel < PCM_CHANNELS; channel++) {
            float aligned = a[channel] + fraction * (b[channel] - a[channel]);
            out[i * PCM_CHANNELS + channel] = aligned + mix * (next[channel] - aligned);
        }
    }
}

static gboolean render_samples(AudioRetime *state, float *output, gint64 first, int count)
{
    gint64 end = MIN(first + count, state->warped_samples);
    for (gint64 at = first; at < end; ) {
        gint64 index = at / BLOCK_SAMPLES;
        gint64 boundary = index * BLOCK_SAMPLES;
        gint64 right = boundary + BLOCK_SAMPLES;
        gint64 mix_start = 0, second = -1, stop = end;
        if (index > 0 && at < boundary + BLEND_SAMPLES) {
            second = index--;
            mix_start = boundary - BLEND_SAMPLES;
            stop = MIN(stop, boundary + BLEND_SAMPLES);
        } else if (right < state->warped_samples) {
            if (at >= right - BLEND_SAMPLES) {
                second = index + 1;
                mix_start = right - BLEND_SAMPLES;
                stop = MIN(stop, right);
            } else {
                stop = MIN(stop, right - BLEND_SAMPLES);
            }
        }
        gint64 length = stop - at;
        AudioBlock *left = get_block(state, index);
        AudioBlock *next = second < 0 ? NULL : get_block(state, second);
        if (!left || (second >= 0 && !next))
            return FALSE;
        float *target = output + (at - first) * PCM_CHANNELS;
        if (next) {
            blend_blocks(left, next, target, at, length, mix_start);
        } else {
            const float *source = left->pcm + (at - left->first) * PCM_CHANNELS;
            memcpy(target, source, length * PCM_CHANNELS * sizeof(float));
        }
        at = stop;
    }
    return TRUE;
}

static int retime_get_audio(mlt_frame frame, void **buffer, mlt_audio_format *format,
                            int *frequency, int *channels, int *samples)
{
    mlt_producer producer = mlt_frame_pop_audio(frame);
    AudioRetime *state = mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(producer), "editroom-audio-retime", NULL);
    gint64 number = mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame), "editroom-audio-frame");
    gint64 first = samples_at(state, number);
    int count = (int)(samples_at(state, number + 1) - first);
    if (*frequency == PCM_RATE && *samples >= MAX(1, count - 1) && *samples <= count + 1)
        count = *samples;
    int size = count * PCM_CHANNELS * sizeof(float);
    float *pcm = mlt_pool_alloc(size);
    if (!pcm)
        return 1;
    memset(pcm, 0, size);
    g_mutex_lock(&state->lock);
    if (!render_samples(state, pcm, first + state->offset_samples, count) && !state->logged_failure) {
        state->logged_failure = TRUE;
        mlt_log(MLT_PRODUCER_SERVICE(producer), MLT_LOG_WARNING, "Unable to prepare pitch-preserving audio.\n");
    }
    g_mutex_unlock(&state->lock);
    *buffer = pcm;
    *format = mlt_audio_f32le;
    *frequency = PCM_RATE;
    *channels = PCM_CHANNELS;
    *samples = count;
    return mlt_frame_set_audio(frame, pcm, *format, size, mlt_pool_release);
}

static int retime_get_frame(mlt_producer producer, mlt_frame_ptr frame, int index)
{
    (void)index;
    *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
    if (!*frame)
        return 1;
    mlt_frame_set_position(*frame, mlt_producer_position(producer));
    mlt_properties_set_int64(MLT_FRAME_PROPERTIES(*frame), "editroom-audio-frame", mlt_producer_frame(producer));
    mlt_frame_push_audio(*frame, producer);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    mlt_frame_push_audio(*frame, (void *)retime_get_audio);
#pragma GCC diagnostic pop
    mlt_producer_prepare_next(producer);
    return 0;
}

static void retime_free(void *data)
{
    AudioRetime *state = data;
    mlt_producer_close(state->source);
    for (guint i = 0; i < G_N_ELEMENTS(state->blocks); i++)
        g_free(state->blocks[i].pcm);
    g_mutex_clear(&state->lock);
    g_free(state);
}

mlt_producer er_audio_retime_producer(mlt_profile profile, const char *resource, double duration,
                                      const ErClip *clip, mlt_position frames, GError **error)
{
    double speed = clip->speed;
    if (!isfinite(speed) || speed < ER_CLIP_SPEED_MIN || speed > ER_CLIP_SPEED_MAX ||
        !isfinite(duration) || duration <= 0 || duration > G_MAXINT32 || frames <= 0)
        goto error;
    if (!clip->has_ramp && (!avfilter_get_by_name("atempo") || !avfilter_get_by_name("abuffer") ||
                           !avfilter_get_by_name("abuffersink")))
        goto error;
    /* Anchor the processing blocks at source zero. Trims and range exports
     * can then read the same audio across a cut in the middle of a curve. */
    double span = er_clip_timeline_span(clip, 0, duration);
    double offset = clip->has_ramp ? er_clip_timeline_span(clip, 0, clip->source_start) : 0;
    if (!isfinite(span) || span <= 0 || span > duration / ER_CLIP_SPEED_MIN + 1 ||
        !isfinite(offset) || offset < 0 || offset > span + 1)
        goto error;
    mlt_producer source = mlt_factory_producer(profile, "loader-nogl", resource);
    if (!source)
        goto error;
    mlt_producer producer = mlt_producer_new(profile);
    if (!producer) {
        mlt_producer_close(source);
        goto error;
    }
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source), "video_index", -1);
    AudioRetime *state = g_new0(AudioRetime, 1);
    state->source = source;
    state->fps = mlt_profile_fps(profile);
    state->speed = speed;
    state->source_samples = llround(duration * PCM_RATE);
    state->warped_samples = llround(span * PCM_RATE);
    state->offset_samples = llround(offset * PCM_RATE);
    state->clock = (ErClip){.speed = speed, .has_ramp = clip->has_ramp, .ramp = clip->ramp};
    state->reversed = clip->reversed;
    g_mutex_init(&state->lock);
    mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
    mlt_properties_set_data(properties, "editroom-audio-retime", state, 0, retime_free, NULL);
    mlt_properties_set(properties, "resource", resource);
    mlt_position length = clip->has_ramp ? frames
        : (mlt_position)CLAMP(ceil(span * state->fps), 1, G_MAXINT32 - 2);
    mlt_properties_set_position(properties, "length", length);
    mlt_producer_set_in_and_out(producer, 0, length - 1);
    producer->get_frame = retime_get_frame;
    return producer;

error:
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法建立保持音高的变速音频。");
    return NULL;
}
