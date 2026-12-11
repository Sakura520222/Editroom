#include "scene_library.hpp"

#ifdef Q_OS_WIN
#include <QImageReader>
#include <winrt/Windows.AI.MachineLearning.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

extern "C" {
#include "source_frames.h"
}

using namespace Qt::StringLiterals;

namespace {

using namespace winrt::Windows::AI::MachineLearning;

constexpr int side = 416;
constexpr int anchors = 3549;
constexpr float threshold = 0.35f;
constexpr std::array labels{
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck", "boat", "traffic light",
    "fire hydrant", "stop sign", "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
    "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard",
    "tennis racket", "bottle", "wine glass", "cup", "fork", "knife", "spoon", "bowl", "banana", "apple",
    "sandwich", "orange", "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "couch",
    "potted plant", "bed", "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard",
    "cell phone", "microwave", "oven", "toaster", "sink", "refrigerator", "book", "clock", "vase",
    "scissors", "teddy bear", "hair drier", "toothbrush",
};
constexpr int columns = int(labels.size()) + 5;

template<typename Runtime, typename Interface>
Interface activationFactory()
{
    // A pooled worker can be the last COM apartment. WinML unloads in that
    // case, so use the named lookup which bypasses C++/WinRT's process cache.
    winrt::hresult_error error;
    auto factory = winrt::try_get_activation_factory<Interface>(winrt::name_of<Runtime>(), error);
    if (!factory)
        throw error;
    return factory;
}

LearningModelSession cpuSession(const LearningModel &model)
{
    const auto device = activationFactory<LearningModelDevice, ILearningModelDeviceFactory>()
                            .Create(LearningModelDeviceKind::Cpu);
    return activationFactory<LearningModelSession, ILearningModelSessionFactory>()
        .CreateFromModelOnDevice(model, device);
}

class Model final {
public:
    explicit Model(const QString &path)
        : model_(activationFactory<LearningModel, ILearningModelStatics>()
                     .LoadFromFilePath(path.toStdWString())),
          session_(cpuSession(model_)),
          bindings_(activationFactory<LearningModelBinding, ILearningModelBindingFactory>()),
          tensors_(activationFactory<TensorFloat, ITensorFloatStatics>()),
          input_(model_.InputFeatures().GetAt(0).Name()), output_(model_.OutputFeatures().GetAt(0).Name())
    {
    }

    bool addFrame(const QImage &source, double seconds, std::array<SceneTag, labels.size()> &tags)
    {
        const auto image = source.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                              .convertToFormat(QImage::Format_RGB888);
        if (image.isNull())
            return false;
        // YOLOX expects planar BGR, 0–255, padded at the right and bottom with 114.
        constexpr int plane = side * side;
        std::vector<float> pixels(3 * plane, 114.0f);
        for (int y = 0; y < image.height(); ++y) {
            const auto *row = image.constScanLine(y);
            for (int x = 0; x < image.width(); ++x) {
                const int position = y * side + x;
                pixels[position] = row[3 * x + 2];
                pixels[plane + position] = row[3 * x + 1];
                pixels[2 * plane + position] = row[3 * x];
            }
        }
        const auto shape = {int64_t(1), int64_t(3), int64_t(side), int64_t(side)};
        const auto binding = bindings_.CreateFromSession(session_);
        binding.Bind(input_, tensors_.CreateFromArray(shape, pixels));
        const auto evaluated = session_.Evaluate(binding, L"");
        const auto tensor = evaluated.Outputs().Lookup(output_).as<TensorFloat>();
        const auto outputShape = tensor.Shape();
        if (outputShape.Size() != 3 || outputShape.GetAt(0) != 1 ||
            outputShape.GetAt(1) != anchors || outputShape.GetAt(2) != columns)
            return false;
        std::vector<float> raw(anchors * columns);
        if (tensor.GetAsVectorView().GetMany(0, raw) != raw.size())
            return false;
        const double time = std::round(seconds * 1000) / 1000;
        for (int i = 0; i < anchors; ++i) {
            const float *row = raw.data() + i * columns;
            if (row[4] < threshold)
                continue;
            const float *best = std::max_element(row + 5, row + columns);
            const float score = row[4] * *best;
            if (!std::isfinite(score) || score < threshold)
                continue;
            auto &tag = tags[best - (row + 5)];
            tag.confidence = std::max(tag.confidence, double(std::min(score, 1.0f)));
            auto &hits = tag.times;
            if (hits.isEmpty() || time > hits.back())
                hits.append(time);
        }
        return true;
    }

private:
    LearningModel model_;
    LearningModelSession session_;
    ILearningModelBindingFactory bindings_;
    ITensorFloatStatics tensors_;
    winrt::hstring input_, output_;
};

struct Apartment {
    Apartment() { winrt::init_apartment(); }
    ~Apartment() { winrt::uninit_apartment(); }
};

bool readFrames(Model &model, const AnalysisSource &source, GCancellable *cancel,
                std::array<SceneTag, labels.size()> &tags)
{
    QList<double> times;
    if (source.kind == ER_MEDIA_IMAGE) {
        QImageReader reader(source.path);
        reader.setAutoTransform(true);
        const auto size = reader.size();
        if (std::max(size.width(), size.height()) > 640)
            reader.setScaledSize(size.scaled(640, 640, Qt::KeepAspectRatio));
        const QImage image = reader.read();
        if (!image.isNull())
            return !g_cancellable_is_cancelled(cancel) && model.addFrame(image, 0, tags);
        times.append(0);
    } else {
        const int count = int(std::clamp(std::round(source.duration), 8.0, 20.0));
        for (int i = 0; i < count; ++i)
            times.append(source.duration * (i + 0.5) / count);
    }
    const QByteArray path = source.path.toUtf8();
    for (qsizetype offset = 0; offset < times.size(); offset += ER_SOURCE_FRAMES_MAX) {
        if (g_cancellable_is_cancelled(cancel))
            return false;
        const auto count = guint(std::min<qsizetype>(ER_SOURCE_FRAMES_MAX, times.size() - offset));
        const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> frames(
            er_source_frames_read(path.constData(), times.constData() + offset, count, 640, cancel, nullptr),
            g_ptr_array_unref);
        if (!frames || frames->len != count)
            return false;
        for (guint i = 0; i < frames->len; ++i) {
            if (g_cancellable_is_cancelled(cancel))
                return false;
            const auto &frame = *static_cast<const ErSourceFrame *>(frames->pdata[i]);
            gsize bytes = 0;
            const auto *data = static_cast<const uchar *>(g_bytes_get_data(frame.rgba, &bytes));
            if (bytes != gsize(frame.width) * frame.height * 4)
                return false;
            const QImage image(data, frame.width, frame.height, frame.width * 4, QImage::Format_RGBA8888);
            if (!model.addFrame(image, frame.time, tags))
                return false;
        }
    }
    return true;
}

} // namespace
#endif

std::optional<QList<SceneTag>> detectScenes(const AnalysisSource &source, const QString &path, GCancellable *cancel)
{
#ifdef Q_OS_WIN
    if (g_cancellable_is_cancelled(cancel))
        return std::nullopt;
    try {
        const Apartment apartment;
        Model model(path);
        std::array<SceneTag, labels.size()> byLabel;
        if (!readFrames(model, source, cancel, byLabel))
            return std::nullopt;
        QList<SceneTag> result;
        for (size_t i = 0; i < labels.size(); ++i) {
            auto &tag = byLabel[i];
            if (!tag.times.isEmpty())
                result.append({QString::fromLatin1(labels[i]), std::move(tag.times), tag.confidence});
        }
        return result;
    } catch (const winrt::hresult_error &) {
        return std::nullopt;
    }
#else
    Q_UNUSED(source);
    Q_UNUSED(path);
    Q_UNUSED(cancel);
    return std::nullopt;
#endif
}
