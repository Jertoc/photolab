#pragma once

// The IPTC Core fields Photo Lab edits besides the title, caption, creator, and copyright (issue #235),
// in one table shared by the catalog, the editor, sidecars, exports, and metadata presets. They are
// carried as XMP only (IPTC Core); no IPTC-IIM is ever written (maintainer decision). Header-only with
// Qt types, so the catalog can use it without Exiv2.

#include "metadata/limits.h"

#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <array>

namespace iptc {

enum Field : int {
    Headline,
    Sublocation,
    City,
    State,
    Country,
    JobId,
    Instructions,
    Credit,
    Source,
    UsageTerms,
    // IPTC Core's CreatorContactInfo: the creator's contact details.
    ContactAddress,
    ContactCity,
    ContactRegion,
    ContactPostalCode,
    ContactCountry,
    ContactPhone,
    ContactEmail,
    ContactWebsite,
    FieldCount
};

inline const QString photoshopNamespace = QStringLiteral("http://ns.adobe.com/photoshop/1.0/");
inline const QString coreNamespace = QStringLiteral("http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/");
inline const QString rightsNamespace = QStringLiteral("http://ns.adobe.com/xap/1.0/rights/");

// The struct holding the contact fields, as Exiv2 names it.
inline constexpr const char *contactInfoKey = "Xmp.iptc.CreatorContactInfo";

enum class Kind {
    Text,     // a plain XMP text property
    LangAlt,  // a language alternative, written in x-default (xmpRights:UsageTerms)
    Contact,  // a text field of the Iptc4xmpCore:CreatorContactInfo struct
};

struct FieldInfo {
    // The name the editor, QML, and metadata presets use.
    const char *key;
    // The photo_metadata column (catalog schema v13).
    const char *column;
    // The Exiv2 key it is read from and written to.
    const char *xmpKey;
    // Its XMP namespace (one of the above) by index: 0 photoshop, 1 Iptc4xmpCore, 2 xmpRights; and its
    // local name in that namespace.
    int ns;
    const char *local;
    Kind kind;
    // A place name (decision 3 on issue #235): exported only with "Include location".
    bool location;
    // Several lines, up to maxCaptionLength, like the caption; otherwise one line up to maxLineLength.
    bool multiline;
};

inline constexpr std::array<FieldInfo, FieldCount> fields{{
    {"headline", "headline", "Xmp.photoshop.Headline", 0, "Headline", Kind::Text, false, false},
    {"sublocation", "sublocation", "Xmp.iptc.Location", 1, "Location", Kind::Text, true, false},
    {"city", "city", "Xmp.photoshop.City", 0, "City", Kind::Text, true, false},
    {"state", "state", "Xmp.photoshop.State", 0, "State", Kind::Text, true, false},
    {"country", "country", "Xmp.photoshop.Country", 0, "Country", Kind::Text, true, false},
    {"jobId", "job_id", "Xmp.photoshop.TransmissionReference", 0, "TransmissionReference", Kind::Text, false, false},
    {"instructions", "instructions", "Xmp.photoshop.Instructions", 0, "Instructions", Kind::Text, false, true},
    {"credit", "credit", "Xmp.photoshop.Credit", 0, "Credit", Kind::Text, false, false},
    {"source", "source", "Xmp.photoshop.Source", 0, "Source", Kind::Text, false, false},
    {"usageTerms", "usage_terms", "Xmp.xmpRights.UsageTerms", 2, "UsageTerms", Kind::LangAlt, false, true},
    {"contactAddress", "contact_address", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrExtadr", 1, "CiAdrExtadr",
     Kind::Contact, false, true},
    {"contactCity", "contact_city", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrCity", 1, "CiAdrCity",
     Kind::Contact, false, false},
    {"contactRegion", "contact_region", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrRegion", 1, "CiAdrRegion",
     Kind::Contact, false, false},
    {"contactPostalCode", "contact_postal_code", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrPcode", 1,
     "CiAdrPcode", Kind::Contact, false, false},
    {"contactCountry", "contact_country", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrCtry", 1, "CiAdrCtry",
     Kind::Contact, false, false},
    {"contactPhone", "contact_phone", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiTelWork", 1, "CiTelWork",
     Kind::Contact, false, false},
    {"contactEmail", "contact_email", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiEmailWork", 1, "CiEmailWork",
     Kind::Contact, false, false},
    {"contactWebsite", "contact_website", "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiUrlWork", 1, "CiUrlWork",
     Kind::Contact, false, false},
}};

// Every field's bit, as PhotoMetadata::iptcUnread holds them.
inline constexpr quint32 allFields = (quint32(1) << FieldCount) - 1;
inline constexpr quint32 bit(int field) { return quint32(1) << field; }

// The field named key, or -1.
inline int fieldIndex(QStringView key) {
    for (int field = 0; field < FieldCount; ++field) {
        if (key == QLatin1String(fields[field].key))
            return field;
    }
    return -1;
}

inline const QString &namespaceOf(int field) {
    const int ns = fields[field].ns;
    return ns == 0 ? photoshopNamespace : ns == 1 ? coreNamespace : rightsNamespace;
}

// The longest value the field holds, in UTF-16 code units after trimming.
inline int maxLength(int field) {
    return fields[field].multiline ? MetadataLimits::maxCaptionLength : MetadataLimits::maxLineLength;
}

} // namespace iptc

// A value for each IPTC field, empty when unset.
struct IptcValues {
    std::array<QString, iptc::FieldCount> values;

    QString &operator[](int field) { return values[field]; }
    const QString &operator[](int field) const { return values[field]; }
    bool isEmpty() const {
        for (const auto &value : values) {
            if (!value.isEmpty())
                return false;
        }
        return true;
    }
    bool operator==(const IptcValues &other) const { return values == other.values; }
    bool operator!=(const IptcValues &other) const { return !(*this == other); }
};
