#pragma once

// Photos stamped with known EXIF and XMP values, written by the tests into a
// temporary directory so no binary fixture is committed.

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QSet>
#include <QStringList>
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

// Stamps the photo already at path with values, as writeStampedPhoto does. Returns an empty string
// on success, otherwise what went wrong.
QString stampPhoto(const QString &path, const QList<MetadataValue> &values);

// Every EXIF, IPTC, and XMP value Exiv2 reads from the photo at path, by key ("Exif.Image.Orientation",
// "Xmp.dc.title"), in Exiv2's text form, plus "comment" for a JPEG comment. On failure, only "error".
QMap<QString, QString> embeddedMetadata(const QString &path);

// Writes a small JPEG or PNG (by path's suffix) carrying private metadata an export must never copy:
// text chunks (PNG) or a comment (JPEG) with "Ann Source" and "Secret place", completeMetadata()'s
// EXIF with GPS, XMP with a GPS position ("33,52.8S"), photoshop:City "Sydney",
// Iptc4xmpCore:Location "Harbour Bridge", and tiff:Orientation 6, and IPTC City "Sydney".
// Returns an empty string on success.
QString writePrivatePhoto(const QString &path);

// What an exported file holds beyond written, the EXIF and XMP keys Photo Lab wrote: any of
// writePrivatePhoto's markers in its bytes, any text chunk Qt reads, and any other metadata key.
// Empty when nothing leaked.
QStringList leakedMetadata(const QString &path, const QSet<QString> &written = {});

// Encodes values (all "Xmp." keys) as an XMP packet with Exiv2's XmpParser::encode and writes
// it to path, as a sidecar. Repeating an array key such as "Xmp.dc.subject" adds an item, and a
// language alternative takes Exiv2's form, for example "lang=x-default Harbour". A value with a type
// is added as that Exiv2 type ("XmpText", "XmpBag", "LangAlt", ...) whatever the property's usual
// form; the type "Struct" adds a struct's head, which its fields ("Xmp.iptc.CreatorContactInfo/
// Iptc4xmpCore:CiAdrCity") need first. Returns an empty string on success, otherwise what went wrong.
QString writeSidecar(const QString &path, const QList<MetadataValue> &values);

// A sidecar Photo Lab must never merge into, with the error readSidecar gives for it.
struct UnmergeableSidecar {
    QByteArray bytes;
    QString error;
};

// Sidecars Exiv2 decodes without an error but incompletely, so a write would lose content: the RDF
// namespace under another prefix, content beside rdf:RDF in x:xmpmeta, and what only the structural
// loss guard notices (one prefix bound to two URIs, a URI without a trailing / or #, rdf:nodeID,
// rdf:resource, and an rdf:datatype qualifier).
QList<UnmergeableSidecar> unmergeableSidecars();

// Sidecars as real apps write them, which must read and merge: Lightroom with masks and a Look,
// darktable with its history, digiKam with face regions, Capture One or Bridge with several
// descriptions, Photo Mechanic with the legacy adobe-xap-filters instruction, and Exiv2's own
// encoding. Each holds the keyword "Sea".
QList<QByteArray> realisticSidecars();

// A sidecar that binds the crs and photoshop prefixes to other URIs, which once leaked into the next
// file Exiv2 encoded.
QByteArray namespacePoisoningSidecar();

// exiftool, the independent reader that cross-checks exports: found on PATH, in /usr/bin, or in Arch's
// /usr/bin/vendor_perl. Empty when it isn't installed; a test then skips its check, or fails when
// PHOTOLAB_REQUIRE_EXIFTOOL is set (as CI sets it).
QString exiftoolPath();

// The values of a photo with a full set of camera fields, a UTC offset, and a
// location in the southern and western hemispheres.
QList<MetadataValue> completeMetadata();

} // namespace photolab_test
