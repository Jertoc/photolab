#pragma once

// Photos stamped with known EXIF and XMP values, written by the tests into a
// temporary directory so no binary fixture is committed.

#include <QByteArray>
#include <QList>
#include <QString>

namespace photolab_test {

// One metadata value. The key's prefix chooses EXIF ("Exif.") or XMP
// ("Xmp."). value uses Exiv2's text form, for example "35/1" for a rational
// or "33/1 52/1 4800/100" for three. type names an Exiv2 type ("Ascii",
// "Rational", "SRational", "Short") to store a value under a type the tag
// doesn't expect; empty keeps the tag's own type.
struct MetadataValue {
    QString key;
    QString value;
    QString type = {};
};

// Writes a small JPEG or PNG (by path's suffix) and stamps it with values.
// Returns an empty string on success, otherwise what went wrong.
QString writeStampedPhoto(const QString &path, const QList<MetadataValue> &values);

// Encodes values (all "Xmp." keys) as an XMP packet with Exiv2's XmpParser::encode and writes
// it to path, as a sidecar. Repeating an array key such as "Xmp.dc.subject" adds an item, and a
// language alternative takes Exiv2's form, for example "lang=x-default Harbour". Returns an empty
// string on success, otherwise what went wrong.
QString writeSidecar(const QString &path, const QList<MetadataValue> &values);

// A sidecar Photo Lab must never merge into, with the error readSidecar gives for it.
struct UnmergeableSidecar {
    QByteArray bytes;
    QString error;
};

// Sidecars Exiv2 decodes without an error but incompletely, so a write would lose content: the RDF
// namespace under another prefix, content beside rdf:RDF in x:xmpmeta, and a value only the loss
// guard notices (an rdf:datatype qualifier Exiv2 drops).
QList<UnmergeableSidecar> unmergeableSidecars();

// The values of a photo with a full set of camera fields, a UTC offset, and a
// location in the southern and western hemispheres.
QList<MetadataValue> completeMetadata();

} // namespace photolab_test
