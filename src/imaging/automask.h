#pragma once

#include <QByteArray>
#include <QImage>
#include <QRectF>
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
    // Empty for a model of one file. Select object (slice 4) runs two, each its own entry with the
    // same id: "encoder" turns the photo into an embedding, and "decoder" an embedding and a box
    // into the map (MobileSAM, SAM's ONNX interface).
    QString part;
};

// The models this build recognizes: IS-Net general use (Apache-2.0) for the subject, skyseg (U²-Net,
// MIT) for the sky, U²-Net human segmentation (Apache-2.0) for people, MobileSAM's encoder and
// decoder (Apache-2.0) for an object in a box, and Depth Anything V2 Small (Apache-2.0, select
// "depth") for lens blur's depth map (issue #25).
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
// to half the processor's cores, and the memory a run takes is freed before it returns. The file is
// read and hashed on every call; the ONNX Runtime session made from those bytes is kept for the two
// models run most recently (issue #244), so running one again skips loading and optimizing it, and the
// session run is always one made from bytes with the hash just read. Safe from several threads.
Result select(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel);

// Runs the depth model in the file at path (one of models, select "depth") on photo (the unturned
// photo developed without masks or lens blur), its long edge scaled to the model's inputSize and
// each side a multiple of 14: the depth map as coverage, Mask::coverageSize of the photo, the
// model's relative inverse depth stretched so the nearest is 255 and the farthest 0 (issue #25).
// A map with no depth in it (every value the same) is InvalidOutput.
Result depth(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel);

// What an encoder made of a photo (Select object): SAM's image embedding, 1x256x64x64, of the photo
// at size, with the encoder's hash. A box on the same photo then needs only the decoder.
struct Embedding {
    std::vector<float> values;
    QSize photo;
    QString encoderSha256;
    bool valid() const { return values.size() == std::size_t(256 * 64 * 64) && !photo.isEmpty(); }
};

// Runs the encoder in the file at path (one of models, part "encoder") on photo, scaled so its long
// edge is 1024: Ok with *embedding filled, or why not (Unrecognized for a file that isn't an encoder).
Status encode(const QString &path, const std::vector<Model> &models, const QImage &photo, Cancel &cancel,
              Embedding *embedding, QString *detail = nullptr);

// Runs the decoder in the file at path (one of models, part "decoder") on embedding with box, in
// fractions of the photo (left, top, right, bottom): the coverage map, of the object in the box, for
// a photo of the embedding's shape. result.model is the decoder.
Result decode(const QString &path, const std::vector<Model> &models, const Embedding &embedding, const QRectF &box,
              Cancel &cancel);

// Frees the kept sessions (see select). A run in progress keeps its own until it finishes.
void releaseSessions();

namespace testing {
// ONNX Runtime sessions made in this process, so tests can see a kept one reused.
quint64 sessionsMade();
}  // namespace testing

}  // namespace automask
