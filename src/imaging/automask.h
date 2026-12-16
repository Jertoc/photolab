#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

// Automatic selections (issue #23): a segmentation model, run on this machine through ONNX Runtime
// on the CPU, finds the photo's subject, sky, or people as a coverage map that a mask keeps (Mask::Auto), so the
// mask renders without the model. Photo Lab ships no model and downloads none: the user picks the
// model's file, which must be one of knownModels() by its SHA-256. The file is read whole and the
// bytes hashed are the bytes run, so a file changed after it was checked can't be run.
namespace automask {

// A model Photo Lab can run: where it comes from and its license (shown to the user), its file's
// SHA-256 (64 lowercase hex digits) and size, what it selects ("subject", "sky" or "people", as the
// recipe's `select`), and how to run it: a square RGB input of inputSize, each channel c (value / 255 -
// mean[c]) / deviation[c] in red, green, blue order, named input, and output, its first output of
// shape [1, 1, inputSize, inputSize], each value the selection's coverage from 0 to 1. training says,
// for the user, what data trained the weights when its terms differ from the weights' license.
struct Model {
    QString id;
    QString name;
    QString license;
    QString source;
    QString sha256;
    qint64 bytes = 0;
    QString select;
    int inputSize = 0;
    QString input;
    QString output;
    std::array<float, 3> mean{0, 0, 0};
    std::array<float, 3> deviation{1, 1, 1};
    QString training;
};

// The models this build recognizes: IS-Net general use (Apache-2.0) for the subject, skyseg (U²-Net,
// MIT) for the sky, and U²-Net human segmentation (Apache-2.0) for people.
const std::vector<Model> &knownModels();

enum class Status {
    Ok,
    // No file, or it can't be read.
    NoModel,
    // The file isn't a model in the list given (its hash or size differs).
    Unrecognized,
    // ONNX Runtime couldn't load or run it (or ran out of memory).
    Failed,
    // The output wasn't a map of the model's size, or held a value that isn't a number.
    InvalidOutput,
    Canceled,
};

// Cancels a running selection from any thread: a file being read stops between chunks, and a model
// running stops through ONNX Runtime's terminate flag.
class Cancel {
public:
    void cancel();
    bool canceled() const { return m_canceled.load(); }
    // Whether the model is running now (for tests that cancel it midway).
    bool modelRunning() {
        std::lock_guard lock(m_lock);
        return m_run != nullptr;
    }

private:
    friend struct Running;
    std::atomic<bool> m_canceled{false};
    std::mutex m_lock;
    void *m_run = nullptr;
};

struct Result {
    Status status = Status::Failed;
    // Format_Grayscale8, Mask::coverageSize of the photo, 255 full weight.
    QImage coverage;
    // The model that ran.
    Model model;
    // ONNX Runtime's message, for a failure.
    QString detail;
};

// Which of models the file at path is, by its size and SHA-256; Unrecognized or NoModel otherwise.
// Reads the whole file.
Status identify(const QString &path, const std::vector<Model> &models, Model *found, Cancel *cancel = nullptr);

// Runs the model in the file at path, which must be one of models, on photo (the unturned photo
// developed without masks, any size): its coverage map for a photo of photo's shape. Threads are held
// to half the processor's cores, and everything the model took is freed before it returns.
Result select(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel);

}  // namespace automask
