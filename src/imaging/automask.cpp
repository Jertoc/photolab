#include "automask.h"

#include "adjustments.h"

#include <QCryptographicHash>
#include <QFile>
#include <QThread>

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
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
}  // namespace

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
    if (!model || model->inputSize <= 0) {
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
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        options.SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        // Freed with the session, not kept for a next run.
        options.DisableCpuMemArena();
        if (cancel.canceled()) {
            result.status = Status::Canceled;
            return result;
        }
        Ort::Session session(environment(), bytes.constData(), std::size_t(bytes.size()), options);
        // The session holds what it needs.
        bytes = QByteArray();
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
                out = session.Run(run, inputs, &value, 1, outputs, 1);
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

}  // namespace automask
