#include "metadata_fixtures.h"

#include "metadata/metadata.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QStandardPaths>

#include <exiv2/exiv2.hpp>

namespace photolab_test {

QString writeStampedPhoto(const QString &path, const QList<MetadataValue> &values) {
    QImage pixels(32, 24, QImage::Format_RGB32);
    pixels.fill(QColor(90, 140, 200));
    if (!pixels.save(path))
        return "Qt could not write " + path;
    return stampPhoto(path, values);
}

QString stampPhoto(const QString &path, const QList<MetadataValue> &values) {
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(std::string(QFile::encodeName(path).constData()));
        if (!image)
            return "Exiv2 could not open " + path;
        image->readMetadata();
        Exiv2::ExifData exif = image->exifData();
        Exiv2::XmpData xmp = image->xmpData();
        for (const auto &entry : values) {
            const std::string key = entry.key.toStdString(), text = entry.value.toStdString();
            if (entry.key.startsWith("Xmp.")) {
                if (xmp[key].setValue(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value;
            } else if (entry.type.isEmpty()) {
                if (exif[key].setValue(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value;
            } else {
                const auto type = Exiv2::TypeInfo::typeId(entry.type.toStdString());
                auto value = Exiv2::Value::create(type);
                if (type == Exiv2::invalidTypeId || !value || value->read(text) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value + " as " + entry.type;
                exif.add(Exiv2::ExifKey(key), value.get());
            }
        }
        image->setExifData(exif);
        image->setXmpData(xmp);
        image->writeMetadata();
    } catch (const std::exception &error) {
        return QString("Exiv2 could not stamp %1: %2").arg(path, QString::fromLocal8Bit(error.what()));
    }
    return {};
}

QString writePrivatePhoto(const QString &path) {
    QImage pixels(32, 24, QImage::Format_RGB32);
    pixels.fill(QColor(90, 140, 200));
    // Text chunks in a PNG, or a comment in a JPEG, which Qt's reader keeps as QImage text.
    pixels.setText("Author", "Ann Source");
    pixels.setText("Secret", "Secret place");
    if (!pixels.save(path))
        return "Qt could not write " + path;
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(std::string(QFile::encodeName(path).constData()));
        if (!image)
            return "Exiv2 could not open " + path;
        image->readMetadata();
        Exiv2::ExifData exif = image->exifData();
        Exiv2::XmpData xmp = image->xmpData();
        for (const auto &entry : completeMetadata())
            exif[entry.key.toStdString()].setValue(entry.value.toStdString());
        xmp["Xmp.exif.GPSLatitude"] = std::string("33,52.8S");
        xmp["Xmp.exif.GPSLongitude"] = std::string("151,12.6W");
        xmp["Xmp.photoshop.City"] = std::string("Sydney");
        xmp["Xmp.Iptc4xmpCore.Location"] = std::string("Harbour Bridge");
        xmp["Xmp.tiff.Orientation"] = std::string("6");
        Exiv2::IptcData iptc = image->iptcData();
        iptc["Iptc.Application2.City"] = std::string("Sydney");
        image->setExifData(exif);
        image->setXmpData(xmp);
        image->setIptcData(iptc);
        if (path.endsWith(".jpg"))
            image->setComment("Ann Source's secret place");
        image->writeMetadata();
    } catch (const std::exception &error) {
        return QString("Exiv2 could not stamp %1: %2").arg(path, QString::fromLocal8Bit(error.what()));
    }
    return {};
}

QStringList leakedMetadata(const QString &path, const QSet<QString> &written) {
    QStringList leaks;
    QFile file(path);
    const QByteArray bytes = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    if (bytes.isEmpty())
        return {"unreadable " + path};
    for (const char *marker : {"Ann Source", "Secret place", "Sydney", "Harbour Bridge", "33,52.8S"}) {
        if (bytes.contains(marker))
            leaks << QString("bytes hold \"%1\"").arg(marker);
    }
    // Qt reads a PNG's metadata chunks as text too; Photo Lab's own XMP and EXIF are checked by key.
    QStringList text = QImage(path).textKeys();
    if (!written.isEmpty()) {
        text.removeAll("XML:com.adobe.xmp");
        text.removeAll("Raw profile type exif");
    }
    if (!text.isEmpty())
        leaks << "text chunks: " + text.join(", ");
    for (const auto &key : embeddedMetadata(path).keys()) {
        if (!written.contains(key) && key != "Exif.Image.ExifTag")
            leaks << "key " + key;
    }
    return leaks;
}

QMap<QString, QString> embeddedMetadata(const QString &path) {
    QMap<QString, QString> values;
    try {
        ensureExiv2Initialized();
        auto image = Exiv2::ImageFactory::open(std::string(QFile::encodeName(path).constData()));
        if (!image)
            return {{"error", "Exiv2 could not open " + path}};
        image->readMetadata();
        for (const auto &datum : image->exifData())
            values.insert(QString::fromStdString(datum.key()), QString::fromStdString(datum.toString()));
        for (const auto &datum : image->iptcData())
            values.insert(QString::fromStdString(datum.key()), QString::fromStdString(datum.toString()));
        for (const auto &datum : image->xmpData())
            values.insert(QString::fromStdString(datum.key()), QString::fromStdString(datum.toString()));
        if (!image->comment().empty())
            values.insert("comment", QString::fromStdString(image->comment()));
    } catch (const std::exception &error) {
        return {{"error", QString::fromLocal8Bit(error.what())}};
    }
    return values;
}

QString writeSidecar(const QString &path, const QList<MetadataValue> &values) {
    try {
        ensureExiv2Initialized();
        Exiv2::XmpData xmp;
        for (const auto &entry : values) {
            if (!entry.key.startsWith("Xmp."))
                return "Not an XMP key: " + entry.key;
            if (entry.type == "Struct") {
                // The head of a struct, which Exiv2 needs before the struct's fields.
                Exiv2::XmpTextValue head;
                head.setXmpStruct();
                xmp.add(Exiv2::XmpKey(entry.key.toStdString()), &head);
            } else if (!entry.type.isEmpty()) {
                // A value of the given Exiv2 type ("XmpText", "XmpBag", "LangAlt", ...), whatever the
                // property's usual form.
                const auto type = Exiv2::TypeInfo::typeId(entry.type.toStdString());
                auto value = Exiv2::Value::create(type);
                if (type == Exiv2::invalidTypeId || !value || value->read(entry.value.toStdString()) != 0)
                    return "Exiv2 rejected " + entry.key + " = " + entry.value + " as " + entry.type;
                xmp.add(Exiv2::XmpKey(entry.key.toStdString()), value.get());
            } else if (xmp[entry.key.toStdString()].setValue(entry.value.toStdString()) != 0) {
                return "Exiv2 rejected " + entry.key + " = " + entry.value;
            }
        }
        std::string packet;
        if (Exiv2::XmpParser::encode(packet, xmp) != 0)
            return "Exiv2 could not encode the sidecar " + path;
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            file.write(packet.data(), qint64(packet.size())) != qint64(packet.size()))
            return "Could not write " + path;
    } catch (const std::exception &error) {
        return QString("Exiv2 could not encode %1: %2").arg(path, QString::fromLocal8Bit(error.what()));
    }
    return {};
}

QList<UnmergeableSidecar> unmergeableSidecars() {
    const QString malformed = "The sidecar is not well-formed XMP.";
    const QString lossy = "The sidecar holds content Photo Lab can't keep, so it can't be merged safely.";
    const QByteArray rdf = "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"";
    const QByteArray meta = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">";
    const QByteArray block = "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\">"
                             "<f:a>KEPT</f:a></rdf:Description></rdf:RDF>";
    return {
        // The RDF namespace under another prefix, or as the default namespace.
        {meta + "<r:RDF xmlns:r=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><r:Description r:about=\"\" "
                "xmlns:f=\"http://f/\"><f:a>PREFIX</f:a></r:Description></r:RDF></x:xmpmeta>", malformed},
        {"<r:RDF xmlns:r=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><r:Description r:about=\"\" "
         "xmlns:f=\"http://f/\"><f:a>PREFIX</f:a></r:Description></r:RDF>", malformed},
        {"<RDF xmlns=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><Description xmlns:f=\"http://f/\">"
         "<f:a>DEFAULT</f:a></Description></RDF>", malformed},
        // An rdf:about attribute under another prefix, on an otherwise ordinary packet.
        {meta + "<rdf:RDF " + rdf + " xmlns:r=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                "<rdf:Description r:about=\"\" xmlns:f=\"http://f/\"><f:a>ATTRIBUTE</f:a></rdf:Description>"
                "</rdf:RDF></x:xmpmeta>", malformed},
        // Content beside rdf:RDF in x:xmpmeta, which Exiv2 ignores.
        {meta + block + "<custom><preset>IMPORTANT</preset></custom></x:xmpmeta>", malformed},
        {meta + block + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\">"
                "<f:b>SECOND</f:b></rdf:Description></rdf:RDF></x:xmpmeta>", malformed},
        {meta + block + "<rdf:Description " + rdf + " rdf:about=\"\" xmlns:f=\"http://f/\"><f:b>LOOSE</f:b>"
                "</rdf:Description></x:xmpmeta>", malformed},
        {meta + block + "<x:extra>EXTRA</x:extra></x:xmpmeta>", malformed},
        {meta + "<?app keep this?>" + block + "</x:xmpmeta>", malformed},
        // Text beside the root.
        {meta + block + "</x:xmpmeta>trailing", malformed},
        // Two descriptions binding one prefix to different URIs: Exiv2 puts both under one of them.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:foo=\"http://a/\"><foo:one>ONE</foo:one>"
                "</rdf:Description><rdf:Description rdf:about=\"\" xmlns:foo=\"http://b/\"><foo:two>TWO</foo:two>"
                "</rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        // A namespace URI without a trailing / or #: Exiv2 adds one, which is another namespace.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:MicrosoftPhoto=\"http://ns.microsoft.com/photo/1.0\">"
                "<MicrosoftPhoto:Rating>50</MicrosoftPhoto:Rating></rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        // A struct given by rdf:nodeID: Exiv2 flattens its fields into top-level properties.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\"><f:a rdf:nodeID=\"n1\"/>"
                "</rdf:Description><rdf:Description rdf:nodeID=\"n1\" xmlns:f=\"http://f/\"><f:b>NODE</f:b>"
                "</rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        // rdf:resource, which Exiv2 writes back as a plain literal.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\">"
                "<f:a rdf:resource=\"http://example.com/RESOURCE\"/></rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        // Managed properties in forms Exiv2 holds as separate keys, which would read as type="Bag" and
        // write back without the items: a keyword with a qualifier, a keyword with a language, a
        // creator with a role, and a title item with a qualifier.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                "xmlns:my=\"http://my/\"><dc:subject><rdf:Bag><rdf:li rdf:parseType=\"Resource\"><rdf:value>Dog</rdf:value>"
                "<my:q>qual</my:q></rdf:li><rdf:li>Cat</rdf:li></rdf:Bag></dc:subject></rdf:Description></rdf:RDF></x:xmpmeta>",
         lossy},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                "<dc:subject><rdf:Bag><rdf:li xml:lang=\"en\">Dog</rdf:li><rdf:li>Cat</rdf:li></rdf:Bag></dc:subject>"
                "</rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                "xmlns:my=\"http://my/\"><dc:creator><rdf:Seq><rdf:li rdf:parseType=\"Resource\"><rdf:value>Ann</rdf:value>"
                "<my:role>photographer</my:role></rdf:li></rdf:Seq></dc:creator></rdf:Description></rdf:RDF></x:xmpmeta>",
         lossy},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                "<dc:creator><rdf:Seq><rdf:li xml:lang=\"en\">Ann</rdf:li></rdf:Seq></dc:creator>"
                "</rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        // What Exiv2 drops outside the statements: attributes on x:xmpmeta (a property, or xml:lang),
        // rdf:ID on a property or a description, and a processing instruction other than xpacket
        // before or after the root. An attribute on an array Exiv2 refuses to decode at all.
        {"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" xmlns:foo=\"http://example.org/foo/\" foo:global=\"keepme\">" + block +
             "</x:xmpmeta>", lossy},
        {"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" xml:lang=\"de\">" + block + "</x:xmpmeta>", lossy},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
                "<dc:subject><rdf:Bag xmlns:f=\"http://f/\" f:note=\"KEEP\"><rdf:li>Hund</rdf:li></rdf:Bag></dc:subject>"
                "</rdf:Description></rdf:RDF></x:xmpmeta>", malformed},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\">"
                "<f:a rdf:ID=\"statement1\">IDENTIFIED</f:a></rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:ID=\"subject1\" xmlns:f=\"http://f/\">"
                "<f:a>IDENTIFIED</f:a></rdf:Description></rdf:RDF></x:xmpmeta>", lossy},
        {"<?app keep this?>" + meta + block + "</x:xmpmeta>", lossy},
        {meta + block + "</x:xmpmeta><?app keep this too?>", lossy},
        // The legacy adobe-xap-filters instruction is allowed only before the root, where old Adobe
        // apps and Photo Mechanic put it.
        {meta + block + "</x:xmpmeta><?adobe-xap-filters esc=\"CRLF\"?>", lossy},
        // Before the root, only its line-end escapes: any other content is a filter Photo Lab
        // doesn't know.
        {"<?adobe-xap-filters esc=\"CRLF\" strip=\"yes\"?>" + meta + block + "</x:xmpmeta>", lossy},
        {"<?adobe-xap-filters esc=\"TAB\"?>" + meta + block + "</x:xmpmeta>", lossy},
        {"<?adobe-xap-filters esc=\"CRLF'?>" + meta + block + "</x:xmpmeta>", lossy},
        {"<?adobe-xap-filters?>" + meta + block + "</x:xmpmeta>", lossy},
        // Only the loss guard notices: Exiv2 drops an rdf:datatype qualifier without an error.
        {meta + "<rdf:RDF " + rdf + "><rdf:Description rdf:about=\"\" xmlns:f=\"http://f/\">"
                "<f:a rdf:datatype=\"http://www.w3.org/2001/XMLSchema#int\">5</f:a></rdf:Description></rdf:RDF>"
                "</x:xmpmeta>", lossy},
    };
}

QList<QByteArray> realisticSidecars() {
    const QByteArray lightroom =
        "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"Adobe XMP Core 7.0-c000 1.000000, 0000/00/00-00:00:00        \">\n"
        " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "  <rdf:Description rdf:about=\"\"\n"
        "    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n"
        "    xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\"\n"
        "    xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"\n"
        "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
        "    xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\"\n"
        "    xmlns:xmpMM=\"http://ns.adobe.com/xap/1.0/mm/\"\n"
        "    xmlns:stEvt=\"http://ns.adobe.com/xap/1.0/sType/ResourceEvent#\"\n"
        "    xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"\n"
        "    xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\"\n"
        "   xmp:Rating=\"3\"\n"
        "   xmp:CreatorTool=\"Adobe Photoshop Lightroom Classic 13.0 (Macintosh)\"\n"
        "   tiff:Make=\"Canon\"\n"
        "   exif:ExposureTime=\"1/250\"\n"
        "   photoshop:City=\"Copenhagen\"\n"
        "   xmpMM:InstanceID=\"xmp.iid:0b8e1a2c\"\n"
        "   crs:Version=\"16.0\"\n"
        "   crs:ProcessVersion=\"15.4\"\n"
        "   crs:WhiteBalance=\"As Shot\"\n"
        "   crs:Exposure2012=\"+0.50\"\n"
        "   crs:HasSettings=\"True\">\n"
        "   <exif:Flash exif:Fired=\"False\" exif:Return=\"0\" exif:Mode=\"2\" exif:Function=\"False\" exif:RedEyeMode=\"False\"/>\n"
        "   <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li><rdf:li>Copenhagen</rdf:li></rdf:Bag></dc:subject>\n"
        "   <lr:hierarchicalSubject><rdf:Bag><rdf:li>Places|Denmark|Copenhagen</rdf:li></rdf:Bag></lr:hierarchicalSubject>\n"
        "   <xmpMM:History><rdf:Seq>\n"
        "    <rdf:li stEvt:action=\"saved\" stEvt:instanceID=\"xmp.iid:0b8e1a2c\" stEvt:when=\"2024-06-16T10:00:00+02:00\" stEvt:softwareAgent=\"Adobe Photoshop Lightroom Classic 13.0 (Macintosh)\" stEvt:changed=\"/metadata\"/>\n"
        "   </rdf:Seq></xmpMM:History>\n"
        "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n"
        "   <crs:Look><rdf:Description crs:Name=\"Adobe Color\" crs:Amount=\"1\" crs:UUID=\"B952C231111CD8E0ECCF14B86BAA7077\" crs:SupportsAmount=\"false\" crs:SupportsMonochrome=\"false\" crs:SupportsOutputReferred=\"false\">\n"
        "    <crs:Group><rdf:Alt><rdf:li xml:lang=\"x-default\">Profiles</rdf:li></rdf:Alt></crs:Group>\n"
        "    <crs:Parameters><rdf:Description crs:Version=\"16.0\" crs:ProcessVersion=\"15.4\" crs:ConvertToGrayscale=\"False\"/></crs:Parameters>\n"
        "   </rdf:Description></crs:Look>\n"
        "   <crs:MaskGroupBasedCorrections><rdf:Seq>\n"
        "    <rdf:li><rdf:Description crs:What=\"Correction\" crs:CorrectionAmount=\"1\" crs:CorrectionActive=\"true\" crs:CorrectionName=\"Sky\" crs:LocalExposure2012=\"-0.35\">\n"
        "     <crs:CorrectionMasks><rdf:Seq>\n"
        "      <rdf:li crs:What=\"Mask/Image\" crs:MaskActive=\"true\" crs:MaskName=\"Select Sky\" crs:MaskBlendMode=\"0\" crs:MaskInverted=\"false\" crs:MaskValue=\"1\" crs:MaskSubType=\"2\"/>\n"
        "     </rdf:Seq></crs:CorrectionMasks>\n"
        "    </rdf:Description></rdf:li>\n"
        "   </rdf:Seq></crs:MaskGroupBasedCorrections>\n"
        "  </rdf:Description>\n"
        " </rdf:RDF>\n"
        "</x:xmpmeta>\n"
        "<?xpacket end=\"w\"?>\n";
    const QByteArray darktable =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"XMP Core 4.4.0-Exiv2\">\n"
        " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "  <rdf:Description rdf:about=\"\"\n"
        "    xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"\n"
        "    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n"
        "    xmlns:xmpMM=\"http://ns.adobe.com/xap/1.0/mm/\"\n"
        "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
        "    xmlns:darktable=\"http://darktable.sf.net/\"\n"
        "   exif:DateTimeOriginal=\"2024:06:15 14:30:45\"\n"
        "   xmp:Rating=\"1\"\n"
        "   xmpMM:DerivedFrom=\"IMG_0001.CR2\"\n"
        "   darktable:import_timestamp=\"63852134400000000\"\n"
        "   darktable:change_timestamp=\"63852134460000000\"\n"
        "   darktable:xmp_version=\"5\"\n"
        "   darktable:raw_params=\"0\"\n"
        "   darktable:auto_presets_applied=\"1\"\n"
        "   darktable:history_end=\"2\"\n"
        "   darktable:iop_order_version=\"4\">\n"
        "   <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>\n"
        "   <darktable:masks_history><rdf:Seq/></darktable:masks_history>\n"
        "   <darktable:history><rdf:Seq>\n"
        "    <rdf:li darktable:num=\"0\" darktable:operation=\"rawprepare\" darktable:enabled=\"1\" darktable:modversion=\"2\" darktable:params=\"000000000000000000000000\" darktable:multi_name=\"\" darktable:multi_priority=\"0\" darktable:blendop_version=\"13\" darktable:blendop_params=\"gz08eJxjYGBgYAFiCQYYOOHEgAZY0QVwggZ7CB6LnRgFAEA6BTY=\"/>\n"
        "    <rdf:li darktable:num=\"1\" darktable:operation=\"exposure\" darktable:enabled=\"1\" darktable:modversion=\"6\" darktable:params=\"00000000000080b9cdcc4c3f\" darktable:multi_name=\"\" darktable:multi_priority=\"0\" darktable:blendop_version=\"13\" darktable:blendop_params=\"gz08eJxjYGBgYAFiCQYYOOHEgAZY0QVwggZ7CB6LnRgFAEA6BTY=\"/>\n"
        "   </rdf:Seq></darktable:history>\n"
        "  </rdf:Description>\n"
        " </rdf:RDF>\n"
        "</x:xmpmeta>\n";
    const QByteArray digikam =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"XMP Core 4.4.0-Exiv2\">\n"
        " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "  <rdf:Description rdf:about=\"\"\n"
        "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
        "    xmlns:digiKam=\"http://www.digikam.org/ns/1.0/\"\n"
        "    xmlns:mwg-rs=\"http://www.metadataworkinggroup.com/schemas/regions/\"\n"
        "    xmlns:stDim=\"http://ns.adobe.com/xap/1.0/sType/Dimensions#\"\n"
        "    xmlns:stArea=\"http://ns.adobe.com/xmp/sType/Area#\"\n"
        "    xmlns:MP=\"http://ns.microsoft.com/photo/1.2/\"\n"
        "    xmlns:MPRI=\"http://ns.microsoft.com/photo/1.2/t/RegionInfo#\"\n"
        "    xmlns:MPReg=\"http://ns.microsoft.com/photo/1.2/t/Region#\">\n"
        "   <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>\n"
        "   <digiKam:TagsList><rdf:Seq><rdf:li>People/Ada</rdf:li><rdf:li>Sea</rdf:li></rdf:Seq></digiKam:TagsList>\n"
        "   <mwg-rs:Regions rdf:parseType=\"Resource\">\n"
        "    <mwg-rs:AppliedToDimensions stDim:w=\"4000\" stDim:h=\"3000\" stDim:unit=\"pixel\"/>\n"
        "    <mwg-rs:RegionList><rdf:Bag>\n"
        "     <rdf:li><rdf:Description mwg-rs:Name=\"Ada\" mwg-rs:Type=\"Face\">\n"
        "      <mwg-rs:Area stArea:x=\"0.5\" stArea:y=\"0.4\" stArea:w=\"0.1\" stArea:h=\"0.12\" stArea:unit=\"normalized\"/>\n"
        "     </rdf:Description></rdf:li>\n"
        "    </rdf:Bag></mwg-rs:RegionList>\n"
        "   </mwg-rs:Regions>\n"
        "   <MP:RegionInfo rdf:parseType=\"Resource\">\n"
        "    <MPRI:Regions><rdf:Bag>\n"
        "     <rdf:li MPReg:PersonDisplayName=\"Ada\" MPReg:Rectangle=\"0.45, 0.34, 0.1, 0.12\"/>\n"
        "    </rdf:Bag></MPRI:Regions>\n"
        "   </MP:RegionInfo>\n"
        "  </rdf:Description>\n"
        " </rdf:RDF>\n"
        "</x:xmpmeta>\n";
    const QByteArray captureOne =
        "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"Adobe XMP Core 5.6-c140\">\n"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        " <rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\">\n"
        "  <xmp:Rating>4</xmp:Rating>\n"
        "  <xmp:Label>Red</xmp:Label>\n"
        " </rdf:Description>\n"
        " <rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        "  <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li></rdf:Bag></dc:subject>\n"
        "  <dc:creator><rdf:Seq><rdf:li>Ada</rdf:li></rdf:Seq></dc:creator>\n"
        " </rdf:Description>\n"
        " <rdf:Description rdf:about=\"\" xmlns:Iptc4xmpCore=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\">\n"
        "  <Iptc4xmpCore:CreatorContactInfo rdf:parseType=\"Resource\">\n"
        "   <Iptc4xmpCore:CiAdrCity>Copenhagen</Iptc4xmpCore:CiAdrCity>\n"
        "   <Iptc4xmpCore:CiEmailWork>ada@example.com</Iptc4xmpCore:CiEmailWork>\n"
        "  </Iptc4xmpCore:CreatorContactInfo>\n"
        "  <Iptc4xmpCore:Location>Harbour</Iptc4xmpCore:Location>\n"
        " </rdf:Description>\n"
        " <rdf:Description rdf:about=\"\" xmlns:exif=\"http://ns.adobe.com/exif/1.0/\">\n"
        "  <exif:Flash rdf:parseType=\"Resource\">\n"
        "   <exif:Fired>False</exif:Fired>\n"
        "   <exif:Mode>2</exif:Mode>\n"
        "  </exif:Flash>\n"
        " </rdf:Description>\n"
        "</rdf:RDF>\n"
        "</x:xmpmeta>\n"
        "<?xpacket end=\"w\"?>\n";
    // An older Adobe toolkit layout, as Photo Mechanic still writes: the adobe-xap-filters
    // instruction before the root, single quotes, an iX namespace on rdf:RDF, and uuid subjects.
    const QByteArray photoMechanic =
        "<?xpacket begin='\xEF\xBB\xBF' id='W5M0MpCehiHzreSzNTczkc9d'?>\n"
        "<?adobe-xap-filters esc=\"CRLF\"?>\n"
        "<x:xmpmeta xmlns:x='adobe:ns:meta/' x:xmptk='XMP toolkit 2.9.1-13, framework 1.6'>\n"
        "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' xmlns:iX='http://ns.adobe.com/iX/1.0/'>\n"
        "<rdf:Description rdf:about='uuid:faf5bdd5-ba3d-11da-ad31-d33d75182f1b' "
        "xmlns:photoshop='http://ns.adobe.com/photoshop/1.0/'>\n"
        " <photoshop:City>Copenhagen</photoshop:City>\n"
        " <photoshop:Credit>Ada</photoshop:Credit>\n"
        "</rdf:Description>\n"
        "<rdf:Description rdf:about='uuid:faf5bdd5-ba3d-11da-ad31-d33d75182f1b' "
        "xmlns:photomechanic='http://ns.camerabits.com/photomechanic/1.0/'>\n"
        " <photomechanic:ColorClass>2</photomechanic:ColorClass>\n"
        " <photomechanic:Tagged>True</photomechanic:Tagged>\n"
        " <photomechanic:Prefs>1:2:0:000123</photomechanic:Prefs>\n"
        "</rdf:Description>\n"
        "<rdf:Description rdf:about='uuid:faf5bdd5-ba3d-11da-ad31-d33d75182f1b' "
        "xmlns:dc='http://purl.org/dc/elements/1.1/'>\n"
        " <dc:subject><rdf:Bag><rdf:li>Sea</rdf:li><rdf:li>Harbour</rdf:li></rdf:Bag></dc:subject>\n"
        " <dc:description><rdf:Alt><rdf:li xml:lang='x-default'>Boats at dusk</rdf:li></rdf:Alt></dc:description>\n"
        "</rdf:Description>\n"
        "</rdf:RDF>\n"
        "</x:xmpmeta>\n"
        "<?xpacket end='w'?>\n";
    QList<QByteArray> sidecars{lightroom, darktable, digikam, captureOne, photoMechanic};
    // Exiv2's own encoding, as the test helper and earlier Photo Lab writes produce it.
    const QString path = QDir::temp().filePath(QString("photolab-realistic-%1.xmp").arg(QCoreApplication::applicationPid()));
    if (writeSidecar(path, {{"Xmp.dc.subject", "Sea"}, {"Xmp.dc.title", "lang=x-default Harbour"},
                            {"Xmp.xmp.Rating", "2"}}).isEmpty()) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
            sidecars.append(file.readAll());
        QFile::remove(path);
    }
    return sidecars;
}

QByteArray namespacePoisoningSidecar() {
    return "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
           "<rdf:Description rdf:about=\"\" xmlns:crs=\"http://example.org/my-settings/\" "
           "xmlns:photoshop=\"http://example.org/my-photoshop/\" crs:Exposure2012=\"POISON\" "
           "photoshop:City=\"POISON\"/></rdf:RDF></x:xmpmeta>";
}

QString exiftoolPath() {
    const QString found = QStandardPaths::findExecutable("exiftool");
    return !found.isEmpty() ? found : QStandardPaths::findExecutable("exiftool", {"/usr/bin", "/usr/bin/vendor_perl"});
}

QList<MetadataValue> completeMetadata() {
    return {
        {"Exif.Image.Make", "Photo Lab Test"},
        {"Exif.Image.Model", "Fixture One"},
        {"Exif.Photo.LensModel", "Test Lens 35mm F1.4"},
        {"Exif.Photo.DateTimeOriginal", "2024:06:15 14:30:45"},
        {"Exif.Photo.OffsetTimeOriginal", "-03:00"},
        {"Exif.Photo.FocalLength", "35/1"},
        {"Exif.Photo.FocalLengthIn35mmFilm", "56"},
        {"Exif.Photo.FNumber", "14/10"},
        {"Exif.Photo.ExposureTime", "1/250"},
        {"Exif.Photo.ISOSpeedRatings", "400"},
        {"Exif.GPSInfo.GPSLatitudeRef", "S"},
        {"Exif.GPSInfo.GPSLatitude", "33/1 52/1 4800/100"},
        {"Exif.GPSInfo.GPSLongitudeRef", "W"},
        {"Exif.GPSInfo.GPSLongitude", "151/1 12/1 3600/100"},
    };
}

} // namespace photolab_test
