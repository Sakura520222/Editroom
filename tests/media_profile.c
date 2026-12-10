/* Optional release-library timing probe; measurements are not correctness tests. */
#include "media.h"
#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_producer.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { SAMPLE_COUNT = 24 };
typedef struct {
    mlt_frame (*process)(mlt_filter, mlt_frame);
    double milliseconds[SAMPLE_COUNT];
    int count;
} FilterTiming;

static int compare_double(const void *a, const void *b)
{
    double left = *(const double *)a, right = *(const double *)b;
    return (left > right) - (left < right);
}

static void report(const char *stage, const double *milliseconds, int count)
{
    if (count < 2)
        return;
    double warm[SAMPLE_COUNT];
    memcpy(warm, milliseconds + 1, (count - 1) * sizeof(double));
    qsort(warm, count - 1, sizeof(double), compare_double);
    g_print("%s: first=%.3f ms, warm n=%d P50=%.3f P95=%.3f max=%.3f ms\n",
            stage, milliseconds[0], count - 1, warm[(count - 1) / 2],
            warm[(int)ceil((count - 1) * 0.95) - 1], warm[count - 2]);
}

static int filter_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                        int *width, int *height, int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    FilterTiming *timing = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),
                                                  "_editroom_profile", NULL);
    gint64 start = g_get_monotonic_time();
    int result = mlt_frame_get_image(frame, pixels, format, width, height, writable);
    if (timing->count < SAMPLE_COUNT)
        timing->milliseconds[timing->count++] = (g_get_monotonic_time() - start) / 1000.0;
    return result;
}

static mlt_frame filter_process(mlt_filter filter, mlt_frame frame)
{
    FilterTiming *timing = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),
                                                  "_editroom_profile", NULL);
    frame = timing->process(filter, frame);
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, filter_image);
    return frame;
}

static gboolean raw_profile(mlt_profile profile, const char *path, gboolean loader)
{
    g_autofree char *resource = loader ? g_strconcat("avformat:", path, NULL) : g_strdup(path);
    mlt_producer producer = mlt_factory_producer(profile, loader ? "loader-nogl" : "avformat", resource);
    if (!producer)
        return FALSE;
    mlt_service service = MLT_PRODUCER_SERVICE(producer);
    for (int i = 0; loader && i < mlt_service_filter_count(service); i++) {
        mlt_filter filter = mlt_service_filter(service, i);
        FilterTiming *timing = g_new0(FilterTiming, 1);
        timing->process = filter->process;
        mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "_editroom_profile", timing, 0, g_free, NULL);
        filter->process = filter_process;
    }
    double times[SAMPLE_COUNT];
    gboolean ok = TRUE;
    for (int i = 0; i < SAMPLE_COUNT; i++) {
        gint64 start = g_get_monotonic_time();
        mlt_producer_seek(producer, 15 + i);
        mlt_frame frame = NULL;
        if (mlt_service_get_frame(service, &frame, 0) || !frame) {
            ok = FALSE;
            break;
        }
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set(properties, "consumer.rescale", "bilinear");
        mlt_properties_set_int(properties, "consumer.progressive", 1);
        uint8_t *pixels = NULL;
        mlt_image_format format = loader ? mlt_image_rgba : mlt_image_none;
        int width = 960, height = 540;
        ok = !mlt_frame_get_image(frame, &pixels, &format, &width, &height, 0) && pixels;
        times[i] = (g_get_monotonic_time() - start) / 1000.0;
        mlt_frame_close(frame);
        if (!ok)
            break;
    }
    if (ok) {
        report(loader ? "loader RGBA 960x540" : "native decoder (source dimensions)", times, SAMPLE_COUNT);
        g_print("Filter durations below are NESTED, not additive.\n");
        for (int i = 0; loader && i < mlt_service_filter_count(service); i++) {
            mlt_properties properties = MLT_FILTER_PROPERTIES(mlt_service_filter(service, i));
            FilterTiming *timing = mlt_properties_get_data(properties, "_editroom_profile", NULL);
            report(mlt_properties_get(properties, "mlt_service"), timing->milliseconds, timing->count);
        }
    }
    mlt_producer_close(producer);
    return ok;
}

static void notified(gpointer data, gboolean frame_ready)
{
    (void)data;
    (void)frame_ready;
}

static gboolean timeline_profile(ErMedia *media, const ErProject *project, GError **error)
{
    const int positions[] = {17, 83, 31, 117, 61, 4, 102, 44, 128, 59, 91, 13};
    double duration = er_project_duration(project);
    for (int sequential = 0; sequential < 2; sequential++) {
        double times[SAMPLE_COUNT];
        for (int i = 0; i < SAMPLE_COUNT; i++) {
            double at = sequential ? 0.25 + i / project->fps : positions[i % G_N_ELEMENTS(positions)] / 30.0;
            at = MIN(at, MAX(0.0, duration - 1.0 / project->fps));
            gint64 start = g_get_monotonic_time();
            int width = 0, height = 0;
            g_autoptr(GBytes) bytes = er_media_seek(media, at, 960, 540, &width, &height, error);
            if (!bytes)
                return FALSE;
            times[i] = (g_get_monotonic_time() - start) / 1000.0;
        }
        report(sequential ? "timeline sequential seek" : "timeline random seek", times, SAMPLE_COUNT);
    }
    double end = MIN(4.0, duration);
    if (end <= 0.25 || !er_media_play_to_notify(media, 0.25, end, 960, 540, notified, NULL, error))
        return FALSE;
    gint64 start = g_get_monotonic_time(), first = 0, last = 0;
    double first_time = 0, last_time = 0;
    int frames = 0, skipped = 0, prior = -1;
    gboolean finished = FALSE;
    while (!finished && g_get_monotonic_time() - start < 60 * G_USEC_PER_SEC) {
        double time = 0;
        int width = 0, height = 0;
        g_autoptr(GBytes) bytes = er_media_playback_frame(media, &time, &width, &height, &finished);
        if (bytes) {
            last = g_get_monotonic_time();
            if (!frames++) {
                first = last;
                first_time = time;
            }
            int position = (int)lround(time * project->fps);
            if (prior >= 0)
                skipped += MAX(0, position - prior - 1);
            prior = position;
            last_time = time;
        } else if (!finished) {
            g_usleep(1000);
        }
    }
    er_media_stop(media);
    if (frames < 2 || last <= first)
        return FALSE;
    g_print("timeline playback: frames=%d delivered=%.3f fps timeline/wall=%.3f skipped=%d wall=%.3f ms ended=%d\n",
            frames, (frames - 1) * 1e6 / (last - first),
            (last_time - first_time) * 1e6 / (last - first), skipped,
            (g_get_monotonic_time() - start) / 1000.0, finished);
    return finished;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: editroom_media_profile <project.room>\n");
        return 2;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(ErMedia) media = NULL;
    g_autoptr(ErProject) project = er_project_load(argv[1], &error);
    if (!project)
        goto fail;
    media = er_media_new(project, &error);
    if (!media)
        goto fail;
    g_print("MLT_REPOSITORY=%s\nMLT_DATA=%s\nSDL_AUDIODRIVER=%s\n",
            g_getenv("MLT_REPOSITORY"), g_getenv("MLT_DATA"), g_getenv("SDL_AUDIODRIVER"));
    mlt_profile profile = mlt_profile_init(NULL);
    if (!profile)
        goto fail;
    profile->width = project->width;
    profile->height = project->height;
    profile->frame_rate_num = (int)lround(project->fps * 1000);
    profile->frame_rate_den = 1000;
    profile->sample_aspect_num = profile->sample_aspect_den = 1;
    profile->display_aspect_num = project->width;
    profile->display_aspect_den = project->height;
    profile->progressive = 1;
    profile->is_explicit = 1;
    profile->colorspace = project->hdr ? mlt_colorspace_bt2020_ncl : mlt_colorspace_bt709;
    gboolean ok = TRUE;
    if (project->assets->len) {
        const ErAsset *asset = project->assets->pdata[0];
        ok = raw_profile(profile, asset->path, FALSE) && raw_profile(profile, asset->path, TRUE);
    }
    mlt_profile_close(profile);
    if (ok)
        ok = timeline_profile(media, project, &error);
    if (ok)
        return 0;
fail:
    g_printerr("Profile failed: %s\n", error ? error->message : "no image, unsupported input or playback timeout");
    return 1;
}
