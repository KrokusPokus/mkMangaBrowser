#ifndef CBZARCHIVE_H
#define CBZARCHIVE_H

#include <QByteArray>
#include <QString>
#include <QStringList>

// Read access to CBZ books (ZIP archives), reading code taken from mkImageViewer.
// A file inside an archive is addressed like a file in a folder: "<Path>/Book.cbz/<Entry>",
// where <Entry> is the path within the archive (may contain folders, separator "/").
namespace CbzArchive {

// Upper limit for an entry that is read into memory (the size stored in the archive is not trusted)
constexpr qint64 kMaxEntrySize = qint64(512) * 1024 * 1024;

bool IsArchiveFile(const QString& sFileName);   // extension .cbz

// "<Path>/Book.cbz/<Entry>" -> archive file and entry; false if sPath does not point into an existing archive
bool SplitPath(const QString& sPath, QString* pArchive = nullptr, QString* pEntry = nullptr);

// Paths of all files (not folders) in the archive, in archive order; false if the archive could not be opened
bool ListFiles(const QString& sArchive, QStringList& aEntries);

// Contents of one entry; false if the archive or the entry could not be read or the entry is larger than nMaxSize
bool ReadEntry(const QString& sArchive, const QString& sEntry, QByteArray& baData, qint64 nMaxSize = kMaxEntrySize);

} // namespace CbzArchive

#endif // CBZARCHIVE_H
