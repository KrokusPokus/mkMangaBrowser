#include "CbzArchive.h"

#include <QFile>
#include <QFileInfo>

#include <memory>

#include "zip/zip.h"

namespace {

struct ZipCloser {
    void operator()(struct zip_t* pZip) const { zip_close(pZip); }
};
using ZipPtr = std::unique_ptr<struct zip_t, ZipCloser>;

ZipPtr OpenZip(const QString& sArchive)
{
    return ZipPtr(zip_open(QFile::encodeName(sArchive).constData(), 0, 'r'));
}

// CP437 (original IBM PC code page) to Unicode for the bytes 0x80 to 0xFF, 0x00 to 0x7F are ASCII
const char16_t kCP437High[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

// Name of the current entry (zip_entry_openbyindex), as in mkImageViewer. Per ZIP specification the name is UTF-8 if
// bit 11 of the general purpose flags is set, otherwise CP437. Archivers like 7-Zip or Windows store names that are
// representable in CP437 that way and add an Info-ZIP Unicode Path extra field with the UTF-8 name, which takes
// precedence (it is only returned if its CRC matches the stored name).
// Backslashes (written by some Windows tools) become "/", so that entry paths look like file paths.
QString EntryName(struct zip_t* pZip)
{
    const char* pchName = zip_entry_name(pZip);
    if (pchName == nullptr)
        return {};
    QString sName;
    size_t nUnicodeLen = 0;
    if (zip_entry_isutf8(pZip) == 1) {
        sName = QString::fromUtf8(pchName);
    }
    else if (const char* pchUnicode = zip_entry_unicodepath(pZip, &nUnicodeLen)) {
        sName = QString::fromUtf8(pchUnicode, static_cast<qsizetype>(nUnicodeLen));
    }
    else {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(pchName); *p != 0; ++p)
            sName += (*p < 0x80) ? QChar(*p) : QChar(kCP437High[*p - 0x80]);
    }
    sName.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return sName;
}

} // namespace

namespace CbzArchive {

bool IsArchiveFile(const QString& sFileName)
{
    return sFileName.endsWith(QLatin1String(".cbz"), Qt::CaseInsensitive);
}

bool SplitPath(const QString& sPath, QString* pArchive, QString* pEntry)
{
    static const QString s_sMarker = QStringLiteral(".cbz/");
    for (qsizetype nPos = sPath.indexOf(s_sMarker, 0, Qt::CaseInsensitive); nPos > 0;
         nPos = sPath.indexOf(s_sMarker, nPos + 1, Qt::CaseInsensitive)) {
        const QString sArchive = sPath.left(nPos + s_sMarker.size() - 1);
        if (QFileInfo(sArchive).isFile()) {
            if (pArchive)
                *pArchive = sArchive;
            if (pEntry)
                *pEntry = sPath.mid(nPos + s_sMarker.size());
            return true;
        }
    }
    return false;
}

bool ListFiles(const QString& sArchive, QStringList& aEntries)
{
    aEntries.clear();
    const ZipPtr zip = OpenZip(sArchive);
    if (!zip)
        return false;
    const ssize_t nTotal = zip_entries_total(zip.get());
    for (ssize_t i = 0; i < nTotal; ++i) {
        if (zip_entry_openbyindex(zip.get(), static_cast<size_t>(i)) != 0)
            continue;
        if (!zip_entry_isdir(zip.get())) {
            const QString sName = EntryName(zip.get());
            if (!sName.isEmpty())
                aEntries.append(sName);
        }
        zip_entry_close(zip.get());
    }
    return nTotal >= 0;
}

bool ReadEntry(const QString& sArchive, const QString& sEntry, QByteArray& baData, qint64 nMaxSize)
{
    baData.clear();
    const ZipPtr zip = OpenZip(sArchive);
    if (!zip)
        return false;
    // Looked up by the decoded name (not zip_entry_open), so that CP437 and Unicode Path names are found as listed
    const ssize_t nTotal = zip_entries_total(zip.get());
    for (ssize_t i = 0; i < nTotal; ++i) {
        if (zip_entry_openbyindex(zip.get(), static_cast<size_t>(i)) != 0)
            continue;
        if (zip_entry_isdir(zip.get()) || EntryName(zip.get()) != sEntry) {
            zip_entry_close(zip.get());
            continue;
        }
        bool bOk = false;
        const unsigned long long nSize = zip_entry_size(zip.get());
        if (nSize <= static_cast<unsigned long long>(nMaxSize)) {
            baData.resize(static_cast<qsizetype>(nSize));
            const ssize_t nRead = nSize == 0 ? 0 : zip_entry_noallocread(zip.get(), baData.data(), static_cast<size_t>(nSize));
            bOk = nRead >= 0 && static_cast<unsigned long long>(nRead) == nSize;
        }
        zip_entry_close(zip.get());
        if (!bOk)
            baData.clear();
        return bOk;
    }
    return false;
}

} // namespace CbzArchive
