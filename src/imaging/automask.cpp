#include "automask.h"

#include "adjustments.h"

#include <QCryptographicHash>
#include <QFile>
#include <QThread>

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <list>
#include <memory>
#include <mutex>
#include <new>

namespace automask {

const std::vector<Model> &knownModels() {
    static const std::vector<Model> models{{
        QStringLiteral("isnet-general-use"),
        QStringLiteral("IS-Net (general use)"),
        QStringLiteral("Apache-2.0"),
        QStringLiteral("https://github.com/danielgatis/rembg/releases/download/v0.0.0/isnet-general-use.onnx"),
        QStringLiteral("60920e99c45464f2ba57bee2ad08c919a52bbf852739e96947fbb4358c0d964a"),
        178648008,
        QStringLiteral("subject"),
        1024,
        QStringLiteral("input_image"),
        QStringLiteral("output_image"),
        {0.5f, 0.5f, 0.5f},
        {1.0f, 1.0f, 1.0f},
        QStringLiteral("trained on the DIS5K dataset, which is for non-commercial research and education only"),
    }, {
        QStringLiteral("skyseg"),
        QStringLiteral("skyseg (U²-Net sky segmentation)"),
        QStringLiteral("MIT"),
        QStringLiteral("https://huggingface.co/JianyuanWang/skyseg/resolve/main/skyseg.onnx"),
        QStringLiteral("ab9c34c64c3d821220a2886a4a06da4642ffa14d5b30e8d5339056a089aa1d39"),
        175997079,
        QStringLiteral("sky"),
        320,
        QStringLiteral("input.1"),
        QStringLiteral("1959"),
        // ImageNet's, as it was trained.
        {0.485f, 0.456f, 0.406f},
        {0.229f, 0.224f, 0.225f},
        // Its author's word (the repository's issue 1), said of their models: ADE20K and their
        // company's data. Which of them trained this file isn't stated, so both are named.
        QStringLiteral("trained on ADE20K, which is for non-commercial research and education only, and private data"),
    }, {
        // rembg's conversion of xuebinqin/U-2-Net's u2net_human_seg.pth (the same MD5 as rembg pins).
        QStringLiteral("u2net_human_seg"),
        QStringLiteral("U²-Net human segmentation"),
        QStringLiteral("Apache-2.0"),
        QStringLiteral("https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2net_human_seg.onnx"),
        QStringLiteral("01eb6a29a5c4d8edb30b56adad9bb3a2a0535338e480724a213e0acfd2d1c73c"),
        175997641,
        QStringLiteral("people"),
        320,
        QStringLiteral("input.1"),
        QStringLiteral("1959"),
        {0.485f, 0.456f, 0.406f},
        {0.229f, 0.224f, 0.225f},
        QStringLiteral("trained on the Supervisely Person dataset, which is for non-commercial use only"),
    }, {
        // MobileSAM (ChaoningZhang/MobileSAM, Apache-2.0) as Acly/MobileSAM's ONNX export (its card
        // says MIT): the TinyViT encoder with SAM's preprocessing in the graph (an HxWx3 float RGB
        // photo, long edge 1024, normalized and padded inside), and the single-mask decoder.
        QStringLiteral("mobilesam"),
        QStringLiteral("MobileSAM image encoder"),
        QStringLiteral("Apache-2.0"),
        QStringLiteral("https://huggingface.co/Acly/MobileSAM/resolve/main/mobile_sam_image_encoder.onnx"),
        QStringLiteral("580f5fb648ea1062c0aabc26217aed56921985f03f0cbbd852bba81d760cc749"),
        28157093,
        QStringLiteral("object"),
        1024,
        QStringLiteral("input_image"),
        QStringLiteral("image_embeddings"),
        {0.0f, 0.0f, 0.0f},
        {1.0f, 1.0f, 1.0f},
        QStringLiteral("trained with Meta's SA-1B dataset, which is for non-commercial research only"),
        QStringLiteral("encoder"),
    }, {
        QStringLiteral("mobilesam"),
        QStringLiteral("MobileSAM mask decoder"),
        QStringLiteral("Apache-2.0"),
        QStringLiteral("https://huggingface.co/Acly/MobileSAM/resolve/main/sam_mask_decoder_single.onnx"),
        QStringLiteral("93915fc7c993ab9d59ab8c9ccd3bce37f7509c81ab4150a74abd4d2abbd8570d"),
        16501323,
        QStringLiteral("object"),
        1024,
        QStringLiteral("image_embeddings"),
        QStringLiteral("masks"),
        {0.0f, 0.0f, 0.0f},
        {1.0f, 1.0f, 1.0f},
        QStringLiteral("trained with Meta's SA-1B dataset, which is for non-commercial research only"),
        QStringLiteral("decoder"),
    }, {
        // Depth Anything V2 Small (depth-anything/Depth-Anything-V2-Small, Apache-2.0; the larger
        // ones are CC-BY-NC) as onnx-community's ONNX export, revision 4472b73: pixel_values
        // 1x3xHxW (each side a multiple of 14) to predicted_depth 1xHxW, relative inverse depth.
        QStringLiteral("depth-anything-v2-small"),
        QStringLiteral("Depth Anything V2 Small"),
        QStringLiteral("Apache-2.0"),
        QStringLiteral("https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/main/onnx/model.onnx"),
        QStringLiteral("afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c"),
        99060839,
        QStringLiteral("depth"),
        518,
        QStringLiteral("pixel_values"),
        QStringLiteral("predicted_depth"),
        {0.485f, 0.456f, 0.406f},
        {0.229f, 0.224f, 0.225f},
        QStringLiteral("trained on synthetic scenes and on 62 million photos labeled by a larger model, from "
                       "datasets that include SA-1B and Virtual KITTI 2, which are for non-commercial use only"),
        QString(),
    }};
    return models;
}

void Cancel::cancel() {
    std::lock_guard lock(m_lock);
    m_canceled = true;
    if (m_run)
        static_cast<Ort::RunOptions *>(m_run)->SetTerminate();
}

// Registers a run's options with a Cancel while the model runs.
struct Running {
    Cancel &cancel;
    bool started = false;
    Running(Cancel &c, Ort::RunOptions &options) : cancel(c) {
        std::lock_guard lock(cancel.m_lock);
        if (cancel.m_canceled)
            return;
        cancel.m_run = &options;
        started = true;
    }
    ~Running() {
        std::lock_guard lock(cancel.m_lock);
        cancel.m_run = nullptr;
    }
};

namespace {
// The whole file, and its hash, read in chunks so a cancel stops it; empty for none.
QByteArray readModel(const QString &path, qint64 most, QString *sha256, Cancel *cancel, bool *canceled) {
    *canceled = false;
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > most)
        return {};
    QByteArray bytes;
    try {
        bytes.resize(file.size());
    } catch (const std::bad_alloc &) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 at = 0;
    while (at < bytes.size()) {
        if (cancel && cancel->canceled()) {
            *canceled = true;
            return {};
        }
        const qint64 read = file.read(bytes.data() + at, std::min<qint64>(8 << 20, bytes.size() - at));
        if (read <= 0)
            return {};
        hash.addData(QByteArrayView(bytes.data() + at, read));
        at += read;
    }
    // Nothing more than its size said.
    char extra;
    if (file.read(&extra, 1) != 0)
        return {};
    *sha256 = QString::fromLatin1(hash.result().toHex());
    return bytes;
}

qint64 largest(const std::vector<Model> &models) {
    qint64 most = 0;
    for (const auto &model : models)
        most = std::max(most, model.bytes);
    return most;
}

const Model *matching(const std::vector<Model> &models, const QString &sha256, qint64 size) {
    for (const auto &model : models)
        if (model.sha256 == sha256 && model.bytes == size)
            return &model;
    return nullptr;
}

Ort::Env &environment() {
    // Errors only: ONNX Runtime's warnings would fill the terminal.
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "photolab");
    return env;
}

// Sessions of the models run most recently, by the SHA-256 and size of the bytes each was made from
// (issue #244): making one (parsing and optimizing the graph) takes far longer than a run, and Select
// object runs its decoder for every box. Two are kept, so the encoder and decoder both stay.
constexpr std::size_t keptSessions = 2;
std::atomic<quint64> sessionsMadeCount{0};

struct CachedSession {
    QString sha256;
    qint64 bytes = 0;
    std::shared_ptr<Ort::Session> session;
};

struct SessionCache {
    std::mutex lock;
    // Most recently used first.
    std::list<CachedSession> sessions;
};

SessionCache &sessionCache() {
    // The environment is made first, so it outlives the sessions at exit.
    environment();
    static SessionCache cache;
    return cache;
}

// Half the cores, one graph at a time, and no memory arena kept between runs.
Ort::SessionOptions sessionOptions() {
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
    options.SetInterOpNumThreads(1);
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    options.DisableCpuMemArena();
    return options;
}

// The session for the model bytes that hashed to sha256: a kept one, else one made from bytes. The
// bytes run are always bytes that hashed to sha256, so a file changed after it was checked is never run.
// bytes is released either way, since the session holds what it needs. Throws Ort::Exception.
std::shared_ptr<Ort::Session> sessionFor(QByteArray &bytes, const QString &sha256) {
    auto &cache = sessionCache();
    const qint64 size = bytes.size();
    {
        std::lock_guard lock(cache.lock);
        for (auto it = cache.sessions.begin(); it != cache.sessions.end(); ++it) {
            if (it->sha256 == sha256 && it->bytes == size) {
                cache.sessions.splice(cache.sessions.begin(), cache.sessions, it);
                bytes = QByteArray();
                return cache.sessions.front().session;
            }
        }
    }
    // Made outside the lock, so a model loading doesn't hold up another's runs.
    auto session = std::make_shared<Ort::Session>(environment(), bytes.constData(), std::size_t(size),
                                                  sessionOptions());
    ++sessionsMadeCount;
    bytes = QByteArray();
    std::lock_guard lock(cache.lock);
    cache.sessions.remove_if([&](const CachedSession &kept) { return kept.sha256 == sha256 && kept.bytes == size; });
    cache.sessions.push_front({sha256, size, session});
    while (cache.sessions.size() > keptSessions)
        cache.sessions.pop_back();
    return session;
}
}  // namespace

void releaseSessions() {
    auto &cache = sessionCache();
    std::lock_guard lock(cache.lock);
    // A run in progress keeps its own reference until it finishes.
    cache.sessions.clear();
}

namespace testing {
quint64 sessionsMade() {
    return sessionsMadeCount.load();
}
}  // namespace testing

Status identify(const QString &path, const std::vector<Model> &models, Model *found, Cancel *cancel) {
    QString sha256;
    bool canceled = false;
    const QByteArray bytes = readModel(path, largest(models), &sha256, cancel, &canceled);
    if (canceled)
        return Status::Canceled;
    if (bytes.isEmpty())
        return QFile::exists(path) ? Status::Unrecognized : Status::NoModel;
    const Model *model = matching(models, sha256, bytes.size());
    if (!model)
        return Status::Unrecognized;
    if (found)
        *found = *model;
    return Status::Ok;
}

Result select(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel) {
    Result result;
    const QSize size = Adjustments::Mask::coverageSize(photo.size());
    if (size.isEmpty()) {
        result.status = Status::Failed;
        return result;
    }
    QString sha256;
    bool canceled = false;
    QByteArray bytes = readModel(path, largest(models), &sha256, &cancel, &canceled);
    if (canceled) {
        result.status = Status::Canceled;
        return result;
    }
    if (bytes.isEmpty()) {
        result.status = QFile::exists(path) ? Status::Unrecognized : Status::NoModel;
        return result;
    }
    const Model *model = matching(models, sha256, bytes.size());
    // A part of a two-file model runs through encode() and decode(), the depth model through depth().
    if (!model || model->inputSize <= 0 || !model->part.isEmpty() || model->select == QLatin1String("depth")) {
        result.status = Status::Unrecognized;
        return result;
    }
    result.model = *model;
    const int side = model->inputSize;
    try {
        // The photo squeezed to the model's square, as it was trained.
        const QImage input = photo.convertToFormat(QImage::Format_RGB888)
                                 .scaled(side, side, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        std::vector<float> tensor(std::size_t(3) * side * side);
        std::array<float, 3> scale, offset;
        for (int c = 0; c < 3; ++c) {
            scale[c] = 1.0f / (255.0f * model->deviation[c]);
            offset[c] = model->mean[c] / model->deviation[c];
        }
        for (int y = 0; y < side; ++y) {
            const uchar *line = input.constScanLine(y);
            for (int x = 0; x < side; ++x)
                for (int c = 0; c < 3; ++c)
                    tensor[(std::size_t(c) * side + y) * side + x] = line[x * 3 + c] * scale[c] - offset[c];
        }
        if (cancel.canceled()) {
            result.status = Status::Canceled;
            return result;
        }
        const auto session = sessionFor(bytes, sha256);
        const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<int64_t, 4> shape{1, 3, side, side};
        Ort::Value value = Ort::Value::CreateTensor<float>(memory, tensor.data(), tensor.size(), shape.data(),
                                                           shape.size());
        const QByteArray inputName = model->input.toUtf8(), outputName = model->output.toUtf8();
        const char *inputs[] = {inputName.constData()};
        const char *outputs[] = {outputName.constData()};
        Ort::RunOptions run;
        std::vector<Ort::Value> out;
        {
            Running running(cancel, run);
            if (!running.started) {
                result.status = Status::Canceled;
                return result;
            }
            try {
                out = session->Run(run, inputs, &value, 1, outputs, 1);
            } catch (const Ort::Exception &) {
                if (cancel.canceled()) {
                    result.status = Status::Canceled;
                    return result;
                }
                throw;
            }
        }
        if (cancel.canceled()) {
            result.status = Status::Canceled;
            return result;
        }
        if (out.size() != 1 || !out[0].IsTensor()) {
            result.status = Status::InvalidOutput;
            return result;
        }
        const auto info = out[0].GetTensorTypeAndShapeInfo();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            info.GetShape() != std::vector<int64_t>{1, 1, side, side}) {
            result.status = Status::InvalidOutput;
            return result;
        }
        const float *data = out[0].GetTensorData<float>();
        QImage map(side, side, QImage::Format_Grayscale8);
        for (int y = 0; y < side; ++y) {
            uchar *line = map.scanLine(y);
            for (int x = 0; x < side; ++x) {
                const float v = data[std::size_t(y) * side + x];
                if (!std::isfinite(v)) {
                    result.status = Status::InvalidOutput;
                    return result;
                }
                line[x] = uchar(std::lround(std::clamp(v, 0.0f, 1.0f) * 255));
            }
        }
        // Back to the photo's shape.
        result.coverage = map.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                              .convertToFormat(QImage::Format_Grayscale8);
        result.status = result.coverage.isNull() ? Status::Failed : Status::Ok;
    } catch (const Ort::Exception &error) {
        result.status = Status::Failed;
        result.detail = QString::fromUtf8(error.what());
    } catch (const std::bad_alloc &) {
        result.status = Status::Failed;
        result.detail = QStringLiteral("out of memory");
    }
    return result;
}

namespace {
// Runs the model bytes (which hashed to sha256) with inputs, as select() does: through its kept
// session or a new one, half the cores, a cancel stopping it. Ok with *out filled, Canceled, or
// Failed with *detail.
Status run(QByteArray &bytes, const QString &sha256, const std::vector<const char *> &inputNames,
           std::vector<Ort::Value> &inputs, const std::vector<const char *> &outputNames, Cancel &cancel,
           std::vector<Ort::Value> *out, QString *detail) {
    try {
        if (cancel.canceled())
            return Status::Canceled;
        const auto session = sessionFor(bytes, sha256);
        Ort::RunOptions options2;
        Running running(cancel, options2);
        if (!running.started)
            return Status::Canceled;
        try {
            *out = session->Run(options2, inputNames.data(), inputs.data(), inputs.size(), outputNames.data(),
                               outputNames.size());
        } catch (const Ort::Exception &) {
            if (cancel.canceled())
                return Status::Canceled;
            throw;
        }
        return cancel.canceled() ? Status::Canceled : Status::Ok;
    } catch (const Ort::Exception &error) {
        if (detail)
            *detail = QString::fromUtf8(error.what());
        return Status::Failed;
    } catch (const std::bad_alloc &) {
        if (detail)
            *detail = QStringLiteral("out of memory");
        return Status::Failed;
    }
}

// The model of part in the file at path, read whole: its bytes, or why not.
Status readPart(const QString &path, const std::vector<Model> &models, const QString &part, Cancel &cancel,
                QByteArray *bytes, Model *found) {
    QString sha256;
    bool canceled = false;
    *bytes = readModel(path, largest(models), &sha256, &cancel, &canceled);
    if (canceled)
        return Status::Canceled;
    if (bytes->isEmpty())
        return QFile::exists(path) ? Status::Unrecognized : Status::NoModel;
    const Model *model = matching(models, sha256, bytes->size());
    if (!model || model->part != part)
        return Status::Unrecognized;
    *found = *model;
    return Status::Ok;
}

// The depth model's input for a photo: the long edge side, each side a multiple of 14 (its patches).
QSize depthSize(const QSize &photo, int side) {
    const double scale = double(side) / std::max(photo.width(), photo.height());
    const auto multiple = [](double v) { return std::max(14, int(std::lround(v / 14)) * 14); };
    return QSize(multiple(photo.width() * scale), multiple(photo.height() * scale));
}

// SAM's size for a photo: the long edge 1024, the other rounded as SAM's ResizeLongestSide does.
QSize samSize(const QSize &photo) {
    const double scale = 1024.0 / std::max(photo.width(), photo.height());
    return QSize(std::clamp(int(photo.width() * scale + 0.5), 1, 1024),
                 std::clamp(int(photo.height() * scale + 0.5), 1, 1024));
}
}  // namespace

Result depth(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel) {
    Result result;
    const QSize size = Adjustments::Mask::coverageSize(photo.size());
    if (photo.isNull() || size.isEmpty()) {
        result.status = Status::Failed;
        return result;
    }
    QString sha256;
    bool canceled = false;
    QByteArray bytes = readModel(path, largest(models), &sha256, &cancel, &canceled);
    if (canceled) {
        result.status = Status::Canceled;
        return result;
    }
    if (bytes.isEmpty()) {
        result.status = QFile::exists(path) ? Status::Unrecognized : Status::NoModel;
        return result;
    }
    const Model *model = matching(models, sha256, bytes.size());
    if (!model || model->select != QLatin1String("depth") || model->inputSize <= 0) {
        result.status = Status::Unrecognized;
        return result;
    }
    result.model = *model;
    const QSize input = depthSize(photo.size(), model->inputSize);
    std::vector<float> tensor;
    try {
        const QImage scaled = photo.convertToFormat(QImage::Format_RGB888)
                                  .scaled(input, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        tensor.resize(std::size_t(3) * input.width() * input.height());
        for (int y = 0; y < input.height(); ++y) {
            const uchar *line = scaled.constScanLine(y);
            for (int x = 0; x < input.width(); ++x)
                for (int c = 0; c < 3; ++c)
                    tensor[(std::size_t(c) * input.height() + y) * input.width() + x] =
                        (line[x * 3 + c] / 255.0f - model->mean[c]) / model->deviation[c];
        }
    } catch (const std::bad_alloc &) {
        result.status = Status::Failed;
        return result;
    }
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<int64_t, 4> shape{1, 3, input.height(), input.width()};
    std::vector<Ort::Value> inputs;
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, tensor.data(), tensor.size(), shape.data(), shape.size()));
    const QByteArray inputName = model->input.toUtf8(), outputName = model->output.toUtf8();
    std::vector<Ort::Value> out;
    result.status = run(bytes, sha256, {inputName.constData()}, inputs, {outputName.constData()}, cancel, &out, &result.detail);
    if (result.status != Status::Ok)
        return result;
    result.status = Status::InvalidOutput;
    if (out.size() != 1 || !out[0].IsTensor())
        return result;
    const auto info = out[0].GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        info.GetShape() != std::vector<int64_t>{1, input.height(), input.width()})
        return result;
    const float *data = out[0].GetTensorData<float>();
    const std::size_t count = std::size_t(input.width()) * input.height();
    if (!std::all_of(data, data + count, [](float v) { return std::isfinite(v); }))
        return result;
    const auto [lowest, highest] = std::minmax_element(data, data + count);
    const float low = *lowest, span = *highest - *lowest;
    if (!(span > 0))
        return result;
    // Sampled at the map's pixel centers, bilinearly, and stretched to 0..255.
    QImage map(size, QImage::Format_Grayscale8);
    const double sx = double(input.width()) / size.width(), sy = double(input.height()) / size.height();
    for (int y = 0; y < size.height(); ++y) {
        uchar *line = map.scanLine(y);
        const double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, double(input.height() - 1));
        const int y0 = int(fy), y1 = std::min(y0 + 1, input.height() - 1);
        const double ty = fy - y0;
        for (int x = 0; x < size.width(); ++x) {
            const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, double(input.width() - 1));
            const int x0 = int(fx), x1 = std::min(x0 + 1, input.width() - 1);
            const double tx = fx - x0;
            const auto at = [&](int px, int py) { return double(data[std::size_t(py) * input.width() + px]); };
            const double v = (at(x0, y0) * (1 - tx) + at(x1, y0) * tx) * (1 - ty) +
                             (at(x0, y1) * (1 - tx) + at(x1, y1) * tx) * ty;
            line[x] = uchar(std::clamp(std::lround(255.0 * (v - low) / span), 0L, 255L));
        }
    }
    result.coverage = map;
    result.status = Status::Ok;
    return result;
}

Status encode(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel,
              Embedding *embedding, QString *detail) {
    if (photo.isNull())
        return Status::Failed;
    QByteArray bytes;
    Model model;
    if (const Status status = readPart(path, models, QStringLiteral("encoder"), cancel, &bytes, &model);
        status != Status::Ok)
        return status;
    const QSize size = samSize(photo.size());
    std::vector<float> tensor;
    try {
        const QImage input = photo.convertToFormat(QImage::Format_RGB888)
                                 .scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        tensor.resize(std::size_t(size.width()) * size.height() * 3);
        for (int y = 0; y < size.height(); ++y) {
            const uchar *line = input.constScanLine(y);
            float *row = tensor.data() + std::size_t(y) * size.width() * 3;
            for (int x = 0; x < size.width() * 3; ++x)
                row[x] = line[x];
        }
    } catch (const std::bad_alloc &) {
        return Status::Failed;
    }
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<int64_t, 3> shape{size.height(), size.width(), 3};
    std::vector<Ort::Value> inputs;
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, tensor.data(), tensor.size(), shape.data(), shape.size()));
    const QByteArray inputName = model.input.toUtf8(), outputName = model.output.toUtf8();
    std::vector<Ort::Value> out;
    const Status status = run(bytes, model.sha256, {inputName.constData()}, inputs, {outputName.constData()}, cancel, &out, detail);
    if (status != Status::Ok)
        return status;
    if (out.size() != 1 || !out[0].IsTensor())
        return Status::InvalidOutput;
    const auto info = out[0].GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        info.GetShape() != std::vector<int64_t>{1, 256, 64, 64})
        return Status::InvalidOutput;
    const float *data = out[0].GetTensorData<float>();
    Embedding made;
    made.values.assign(data, data + std::size_t(256) * 64 * 64);
    if (!std::all_of(made.values.begin(), made.values.end(), [](float v) { return std::isfinite(v); }))
        return Status::InvalidOutput;
    made.photo = photo.size();
    made.encoderSha256 = model.sha256;
    *embedding = std::move(made);
    return Status::Ok;
}

Result decode(const QString &path, const std::vector<Model> &models, const Embedding &embedding, const QRectF &box,
              Cancel &cancel) {
    Result result;
    const QSize size = Adjustments::Mask::coverageSize(embedding.photo);
    const QRectF unit(0, 0, 1, 1);
    if (!embedding.valid() || size.isEmpty() || !box.isValid() || !unit.contains(box)) {
        result.status = Status::Failed;
        return result;
    }
    QByteArray bytes;
    if (const Status status = readPart(path, models, QStringLiteral("decoder"), cancel, &bytes, &result.model);
        status != Status::Ok) {
        result.status = status;
        return result;
    }
    // SAM's prompt: the box's corners, labels 2 and 3, in the 1024 frame of the encoder's input; the
    // map comes back at orig_im_size, here the coverage map's, as logits.
    const QSize sam = samSize(embedding.photo);
    std::vector<float> values = embedding.values;
    std::vector<float> coords{float(box.left() * sam.width()), float(box.top() * sam.height()),
                              float(box.right() * sam.width()), float(box.bottom() * sam.height())};
    std::vector<float> labels{2, 3};
    std::vector<float> maskInput(std::size_t(256) * 256, 0.0f), hasMask{0}, origin{float(size.height()), float(size.width())};
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<int64_t, 4> embeddingShape{1, 256, 64, 64}, maskShape{1, 1, 256, 256};
    const std::array<int64_t, 3> coordsShape{1, 2, 2};
    const std::array<int64_t, 2> labelsShape{1, 2};
    const std::array<int64_t, 1> one{1}, two{2};
    std::vector<Ort::Value> inputs;
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, values.data(), values.size(), embeddingShape.data(), 4));
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, coords.data(), coords.size(), coordsShape.data(), 3));
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, labels.data(), labels.size(), labelsShape.data(), 2));
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, maskInput.data(), maskInput.size(), maskShape.data(), 4));
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, hasMask.data(), 1, one.data(), 1));
    inputs.push_back(Ort::Value::CreateTensor<float>(memory, origin.data(), 2, two.data(), 1));
    std::vector<Ort::Value> out;
    result.status = run(bytes, result.model.sha256,
                        {"image_embeddings", "point_coords", "point_labels", "mask_input", "has_mask_input",
                         "orig_im_size"},
                        inputs, {"masks"}, cancel, &out, &result.detail);
    if (result.status != Status::Ok)
        return result;
    if (out.size() != 1 || !out[0].IsTensor()) {
        result.status = Status::InvalidOutput;
        return result;
    }
    const auto info = out[0].GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        info.GetShape() != std::vector<int64_t>{1, 1, size.height(), size.width()}) {
        result.status = Status::InvalidOutput;
        return result;
    }
    const float *data = out[0].GetTensorData<float>();
    QImage map(size, QImage::Format_Grayscale8);
    for (int y = 0; y < size.height(); ++y) {
        uchar *line = map.scanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            const float logit = data[std::size_t(y) * size.width() + x];
            if (std::isnan(logit)) {
                result.status = Status::InvalidOutput;
                return result;
            }
            // The logit as a weight: 0 is SAM's threshold, so half covered.
            line[x] = uchar(std::lround(255.0 / (1.0 + std::exp(-double(std::clamp(logit, -50.0f, 50.0f))))));
        }
    }
    result.coverage = map;
    result.status = Status::Ok;
    return result;
}

}  // namespace automask
