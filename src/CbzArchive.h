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

// Helper files that macOS adds to archives: folder "__MACOSX" and "._<Name>" (resource forks, also of images).
// They are left out when listing, unpacking and packing.
bool IsMacHelperFile(const QString& sEntry);

// Paths of all files (not folders) in the archive, in archive order; false if the archive could not be opened
bool ListFiles(const QString& sArchive, QStringList& aEntries);

// Contents of one entry; false if the archive or the entry could not be read or the entry is larger than nMaxSize
bool ReadEntry(const QString& sArchive, const QString& sEntry, QByteArray& baData, qint64 nMaxSize = kMaxEntrySize);

// Unpacks all files of sArchive into the new folder sTargetDir (must not exist yet). A folder that contains all
// entries is left out, so that the pages end up directly in sTargetDir. Entries whose path leads outside
// (absolute, "..") make it fail. Works in a temporary folder "_<Name>.unpacking" next to sTargetDir (ignored by
// the library because of the "_"), which is only renamed on success and removed otherwise.
bool Unpack(const QString& sArchive, const QString& sTargetDir);

// Packs all files of sDir (also in subfolders; paths relative to sDir, naturally sorted) into the new file sArchive
// (must not exist yet), uncompressed. Temporary file "_<Name>.packing" next to sArchive, as for Unpack.
bool Pack(const QString& sDir, const QString& sArchive);

} // namespace CbzArchive

#endif // CBZARCHIVE_H
