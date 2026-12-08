#include "mcp.hpp"
#include "editor.hpp"
#include "preview.hpp"

extern "C" {
#include "source_frames.h"
}

#include <QBuffer>
#include <QColorSpace>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFuture>
#include <QImageReader>
#include <QImageWriter>
#include <QLocale>
#include <QPainter>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>

namespace {

struct ImageResult {
    QByteArray bytes;
    QString error;
};

struct ImageJob {
    std::shared_ptr<GCancellable> cancel;
    QFuture<ImageResult> image;
    std::array<double, ER_SOURCE_FRAMES_MAX> times{};
    guint count = 0;
};

QByteArray encodeImage(QImage image, const QByteArray &format, QString &error)
{
    if (image.isNull()) {
        if (error.isEmpty())
            error = QObject::tr("Could not render the picture.");
        return {};
    }
    image.setColorSpace(QColorSpace(QColorSpace::SRgb));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, format);
    if (format == "jpeg")
        writer.setQuality(80);
    if (!writer.write(image)) {
        error = writer.errorString();
        return {};
    }
    return bytes;
}

QImage sourceCell(const GPtrArray *frames, guint index)
{
    const auto *frame = static_cast<const ErSourceFrame *>(frames->pdata[index]);
    return rgbaPreviewImage(g_bytes_ref(frame->rgba), frame->width, frame->height);
}

QImage contactSheet(const GPtrArray *frames, const double *times, const QFont &font)
{
    const QImage first = sourceCell(frames, 0);
    if (first.isNull())
        return {};
    const int count = int(frames->len);
    const int columns = count <= 4 ? count : count <= 6 ? 3 : 4;
    const int rows = (count + columns - 1) / columns;
    constexpr int gap = 4;
    const QSize cell = first.size();
    QImage sheet(columns * cell.width() + (columns - 1) * gap,
                 rows * cell.height() + (rows - 1) * gap, QImage::Format_RGB32);
    if (sheet.isNull())
        return {};
    sheet.fill(QColor(26, 26, 26));
    QPainter painter(&sheet);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setFont(font);
    const QFontMetrics metrics(font);
    for (int i = 0; i < count; ++i) {
        const QImage image = i == 0 ? first : sourceCell(frames, guint(i));
        if (image.isNull())
            return {};
        const QRect box(QPoint((i % columns) * (cell.width() + gap),
                               (i / columns) * (cell.height() + gap)), cell);
        const QSize fitted = image.size().scaled(cell, Qt::KeepAspectRatio);
        const QRect picture(box.x() + (cell.width() - fitted.width()) / 2,
                            box.y() + (cell.height() - fitted.height()) / 2, fitted.width(), fitted.height());
        painter.drawImage(picture, image);

        // The labels are the requested times. The decoder independently
        // selects the correct sample on the original presentation clock.
        const QString label = QLocale::c().toString(times[i], 'f', 1) + u's';
        const int x = box.left() + 4, y = box.top() + 4;
        painter.save();
        painter.setClipRect(box);
        painter.fillRect(QRect(x, y, metrics.horizontalAdvance(label) + 8, metrics.height() + 4),
                         QColor(0, 0, 0, 153));
        painter.setPen(Qt::white);
        painter.drawText(x + 4, y + 2 + metrics.ascent(), label);
        painter.restore();
    }
    painter.end();
    return sheet;
}

QByteArray timelinePicture(const ErProject *project, double time, GCancellable *cancel, QString &error)
{
    int width = 0, height = 0;
    GError *failure = nullptr;
    GBytes *pixels = er_media_snapshot(project, time, &width, &height, cancel, &failure);
    const CoreError owned(failure);
    if (owned)
        error = QString::fromUtf8(owned->message);
    return encodeImage(rgbaPreviewImage(pixels, width, height), "png", error);
}

QByteArray sourcePictures(const QByteArray &file, const double *times, guint count, const QFont &font,
                          GCancellable *cancel, QString &error)
{
    if (!count) {
        // Qt's still-image handlers preserve embedded ICC profiles such as
        // Display P3. Use the media decoder for other formats and untagged
        // pictures, including formats with video-style HDR metadata.
        QImageReader reader(QString::fromUtf8(file));
        reader.setAutoTransform(true);
        const auto format = reader.format();
        if (format == "jpeg" || format == "png" || format == "webp") {
            const QSize size = reader.size();
            if (std::max(size.width(), size.height()) > 768)
                reader.setScaledSize(size.scaled(768, 768, Qt::KeepAspectRatio));
            const QImage still = reader.read();
            if (!still.isNull() && still.colorSpace().isValid() && !g_cancellable_is_cancelled(cancel)) {
                QImage display = still.convertedToColorSpace(QColorSpace(QColorSpace::SRgb));
                if (std::max(display.width(), display.height()) > 768)
                    display = display.scaled(768, 768, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                if (!display.isNull())
                    return encodeImage(display, "jpeg", error);
            }
        }
    }
    GError *failure = nullptr;
    const double stillTime = 0;
    const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> frames(
        er_source_frames_read(file.constData(), count ? times : &stillTime, count ? count : 1,
                              count ? 360 : 768, cancel, &failure), g_ptr_array_unref);
    const CoreError owned(failure);
    if (!frames || frames->len != (count ? count : 1)) {
        error = owned ? QString::fromUtf8(owned->message) : QObject::tr("Could not decode the source.");
        return {};
    }
    return encodeImage(count ? contactSheet(frames.get(), times, font) : sourceCell(frames.get(), 0),
                       "jpeg", error);
}

} // namespace

gpointer QtMcp::imageStart(gpointer self, const ErMcpState *state, const ErMcpImageRequest *request,
                           GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!mcp.m_editor || mcp.m_editor != state->editor || !state->project) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The image project is unavailable.");
        return nullptr;
    }
    if (request->count > ER_SOURCE_FRAMES_MAX || (request->asset && !request->asset->path)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "The image source or frame count is invalid.");
        return nullptr;
    }
    if (!mcp.m_imageSlots.tryAcquire()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Too many image requests are running.");
        return nullptr;
    }
    auto job = std::make_unique<ImageJob>();
    job->cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    job->count = request->count;
    std::copy_n(request->times, job->count, job->times.begin());
    const auto project = request->asset ? ProjectSnapshot{} :
        ProjectSnapshot(er_project_copy(state->project), ProjectDeleter{});
    const QByteArray file = request->asset ? QByteArray(request->asset->path) : QByteArray{};
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(15);
    font.setWeight(QFont::DemiBold);
    job->image = QtConcurrent::run(&mcp.m_imagePool,
        [project, file, time = request->time, times = job->times, count = job->count, font,
         cancel = job->cancel, tokens = &mcp.m_imageSlots] {
            const auto release = qScopeGuard([tokens] { tokens->release(); });
            ImageResult result;
            if (g_cancellable_is_cancelled(cancel.get()))
                return result;
            result.bytes = project ? timelinePicture(project.get(), time, cancel.get(), result.error)
                                   : sourcePictures(file, times.data(), count, font, cancel.get(), result.error);
            return result;
        });
    return job.release();
}

gboolean QtMcp::imagePoll(gpointer data, ErMcpImageResult *result, GError **error)
{
    const auto &job = *static_cast<ImageJob *>(data);
    if (!job.image.isFinished())
        return FALSE;
    const auto image = job.image.result();
    if (image.bytes.isEmpty()) {
        const auto reason = image.error.isEmpty() ? QObject::tr("Could not render the picture.") : image.error;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, reason.toUtf8().constData());
        return FALSE;
    }
    result->image = g_bytes_new(image.bytes.constData(), gsize(image.bytes.size()));
    result->count = job.count;
    std::copy_n(job.times.begin(), job.count, result->times);
    return TRUE;
}

void QtMcp::imageFree(gpointer data)
{
    std::unique_ptr<ImageJob> job(static_cast<ImageJob *>(data));
    if (job)
        g_cancellable_cancel(job->cancel.get());
}
