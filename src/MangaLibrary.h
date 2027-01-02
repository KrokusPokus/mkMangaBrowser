#ifndef MANGALIBRARY_H
#define MANGALIBRARY_H

#include <QList>
#include <QString>
#include <QStringList>

// Fields that can be used for grouping, sorting and labeling
enum class EField {
    None,
    Author,
    Title,
    Series,
    Type,
    Date,
    DateYM          // grouping only (year/month)
};

QString FieldKey(EField eField);                        // "Author", ... or "|" for None
EField  FieldFromKey(const QString& sKey, EField eFallback);

struct SChapter {
    int     nNumber = 0;        // N of chN_*, starting at 1 (there may be gaps if "chapters=" is empty)
    QString sStart;             // page base name, e.g. "028": opening the chapter starts here
    QString sCover;             // page base name of the title image, e.g. "029-030" (empty: use sStart)
    QString sTitleOrig;
    QString sTitle;
};

// Contents of the meta text file in a book folder:
//   author_orig=, author=, title_orig=, title=, series_orig=, series=, type=, date=, cover=, chapters=,
//   ch<N>_start=, ch<N>_cover=, ch<N>_title_orig=, ch<N>_title=
// Specification: doc/MetadataFormat.md
struct SBookMeta {
    QString         sAuthorOrig;
    QString         sAuthor;
    QString         sTitleOrig;
    QString         sTitle;
    QString         sSeriesOrig;
    QString         sSeries;
    QString         sType;          // "manga", ...
    QString         sDate;          // "YYYY-MM-DD", "YYYY", ...
    QString         sCover;         // page base name, e.g. "000a"
    QList<SChapter> aChapters;
};

// One book (= folder <Manga>/<Author>/<Author (Date) Title>, or CBZ file <Manga>/<Author>/<Author (Date) Title>.cbz).
// Paths of files inside a CBZ are "<Book>.cbz/<Entry>" (see CbzArchive).
struct SBook {
    SBookMeta   meta;
    QString     sBookPath;          // book folder or CBZ file
    bool        bArchive = false;   // sBookPath is a CBZ file
    QString     sMetaPath;          // <book>/metadata.conf, or empty if it does not exist
    QString     sCoverPath;         // full path of the cover image or empty
    QString     sThumbMarker;       // "<AuthorFolder>_<BookFolder>" (CBZ: "<AuthorFolder>_<Book>.cbz") -> file name in the thumbnail cache
    QStringList aPages;             // image files, relative to the book folder or within the archive, naturally sorted

    // Taken from the meta file, otherwise from the folder name "Author (Date) Title"
    QString     sAuthor;
    QString     sTitle;
    QString     sDate;

    // set by the filter
    bool        bInScope = true;    // passes the group filters (otherwise not part of any group)
    bool        bVisible = true;    // in scope and passes the text filter
    bool        bShaded  = false;

    QString Field(EField eField) const;
    QString PagePath(const QString& sBaseName) const;   // image whose base name matches, or empty
    QString ChapterCoverPath(int nChapter) const;       // title image (chN_cover, if empty chN_start), or empty if not found
};

namespace MangaLibrary {

extern const QString kMetaFileName;     // "metadata.conf"

// Reads all books from <Manga>/<Author>/<Book> (folders and CBZ files; names starting with "_" are ignored).
// A book folder with images but without metadata.conf gets a new one, generated from the folder names
// (see doc/MetadataFormat.md); a CBZ is only read. Files that could not be written and archives
// that could not be read are reported in pErrors.
QList<SBook> Load(const QString& sMangaDir, QStringList* pErrors = nullptr);

// After unpacking a CBZ to sBookPath: if there is no metadata.conf directly in the folder, writes the one that was used
// for the CBZ (it may be in a subfolder there), otherwise a new one
bool AddMetaToUnpacked(const SBook& archive, const QString& sBookPath);

// Reading position saved by mkImageViewer (~/.config/mkProjects/mkImageViewer_bookmarks.conf, only read here): the file to
// open in order to continue there, or empty if there is no bookmark for the book. For a book folder this is the image
// file (only images directly in the folder); for a CBZ it is the CBZ itself, mkImageViewer then goes to the bookmark.
// pPage: the page to display, i.e. the base name of the image (as in chN_start) or the page number in a CBZ
QString BookmarkPath(const SBook& book, QString* pPage = nullptr);

// Read only (for the info popup); sMetaPath may point into a CBZ
SBookMeta ReadMeta(const QString& sMetaPath);

bool IsImageFile(const QString& sFileName);
int CompareLogical(const QString& s1, const QString& s2);

// Order of the pages of a book, folder by folder. Must match ArchivePathLess() in mkImageViewer (FileList.cpp), otherwise
// the reader starts at a different page than the first one here.
bool PagePathLess(const QString& sPath, const QString& sOther);

} // namespace MangaLibrary

#endif // MANGALIBRARY_H
