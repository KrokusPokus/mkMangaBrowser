#include "MangaLibrary.h"

#include "CbzArchive.h"

#include <QCollator>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMap>
#include <QObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

namespace {

const QCollator& LogicalCollator()
{
    static const QCollator s_collator = [] {
        QCollator c;
        c.setNumericMode(true);
        c.setCaseSensitivity(Qt::CaseInsensitive);
        return c;
    }();
    return s_collator;
}

QStringList SortedEntries(const QString& sDir, QDir::Filters filters, const QStringList& aNameFilters = {})
{
    QStringList a = QDir(sDir).entryList(aNameFilters, filters);
    std::sort(a.begin(), a.end(), [](const QString& s1, const QString& s2) { return LogicalCollator().compare(s1, s2) < 0; });
    return a;
}

// Upper limit for metadata.conf inside a CBZ (it is read into memory as a whole)
constexpr qint64 kMaxMetaSize = 1024 * 1024;

// metadata.conf is UTF-8 without BOM. sPath may point into a CBZ ("<Book>.cbz/metadata.conf").
QString ReadText(const QString& sPath)
{
    if (QString sArchive, sEntry; CbzArchive::SplitPath(sPath, &sArchive, &sEntry)) {
        QByteArray ba;
        return CbzArchive::ReadEntry(sArchive, sEntry, ba, kMaxMetaSize) ? QString::fromUtf8(ba) : QString();
    }
    QFile f(sPath);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

bool WriteText(const QString& sPath, const QString& sText)
{
    QSaveFile f(sPath);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(sText.toUtf8());    // UTF-8 without BOM, LF line endings
    return f.commit();
}

// Book folder name -> title and date. Tried in this order:
//   "Text (Date) Text"  e.g. "Kishiro Yukito (1991-09-19) Battle Angel Alita v01"
//   "(Date) Text"       e.g. "(1991-09-19) Battle Angel Alita v01"
//   otherwise the folder name is the title and the date stays empty.
// "Date" is YYYY, YYYY-MM or YYYY-MM-DD, so that other text in parentheses is not taken for a date.
void ParseFolderName(const QString& sName, QString& sDate, QString& sTitle)
{
    static const QRegularExpression s_reFull(QStringLiteral(R"(^(.+?)\s+\((\d{4}(?:-\d{2}){0,2})\)\s+(.+)$)"));
    static const QRegularExpression s_reDateTitle(QStringLiteral(R"(^\((\d{4}(?:-\d{2}){0,2})\)\s+(.+)$)"));

    if (const QRegularExpressionMatch m = s_reFull.match(sName); m.hasMatch()) {
        sDate  = m.captured(2);
        sTitle = m.captured(3).trimmed();
    }
    else if (const QRegularExpressionMatch m2 = s_reDateTitle.match(sName); m2.hasMatch()) {
        sDate  = m2.captured(1);
        sTitle = m2.captured(2).trimmed();
    }
    else {
        sDate.clear();
        sTitle = sName;
    }
}

// New metadata.conf from the folder names (layout as in the original files; empty fields for manual editing)
QString GenerateMeta(const QString& sAuthorFolderName, const QString& sBookFolderName, const QStringList& aPages)
{
    QString sDate, sTitle;
    ParseFolderName(sBookFolderName, sDate, sTitle);
    const QString sCover = aPages.isEmpty() ? QString() : QFileInfo(aPages.first()).completeBaseName();
    return QStringLiteral("author_orig=\nauthor=%1\n\ntitle_orig=\ntitle=%2\n\nseries_orig=\nseries=\n\ntype=\ndate=%3\n\ncover=%4\nchapters=\n")
        .arg(sAuthorFolderName, sTitle, sDate, sCover);
}

// Key of a "key=value" line in lower case, or empty for empty lines, comments and lines without "="
QString LineKey(const QString& sRawLine)
{
    const QString sLine = sRawLine.trimmed();
    const qsizetype nPos = sLine.indexOf(QLatin1Char('='));
    if (nPos <= 0 || sLine.startsWith(QLatin1Char(';')) || sLine.startsWith(QLatin1Char('#')))
        return {};
    return sLine.left(nPos).trimmed().toLower();
}

// "ch12_title" -> 12 and "title"; -1 if the key is not a chapter key
int ChapterOfKey(const QString& sKey, QString* pField = nullptr)
{
    static const QRegularExpression s_re(QStringLiteral(R"(^ch(\d+)_(.+)$)"));
    const QRegularExpressionMatch m = s_re.match(sKey);
    if (!m.hasMatch())
        return -1;
    if (pField)
        *pField = m.captured(2);
    return m.captured(1).toInt();
}

// Adjusts the chapter entries of an existing metadata.conf to "chapters=N" (only if N is a number):
//  - entries of chapters > N are removed (all chN_* keys, also unknown ones)
//  - missing chN_start/cover/title_orig/title of chapters 1..N are added with empty values.
//    Within a chapter they are inserted in this order next to the existing keys; a missing chapter
//    is added as a block after the previous chapter (chapter 1: after "chapters=").
// All other lines stay unchanged. The file is only written if something changed.
bool UpdateChapterEntries(const QString& sPath, QStringList* pErrors)
{
    static const QStringList s_aFields = { QStringLiteral("start"), QStringLiteral("cover"),
                                           QStringLiteral("title_orig"), QStringLiteral("title") };
    const QString sOriginal = ReadText(sPath);
    QStringList aRawLines = sOriginal.split(QLatin1Char('\n'));
    if (!aRawLines.isEmpty() && aRawLines.last().isEmpty())
        aRawLines.removeLast(); // final line break

    // Every line is parsed only once, otherwise loading gets very slow with many chapters
    struct SLine {
        QString sText;
        int     nChapter = -1;  // -1: not a chapter entry
        QString sField;
    };
    QList<SLine> aLines;
    aLines.reserve(aRawLines.size());
    for (const QString& sRawLine : std::as_const(aRawLines)) {
        SLine line{ sRawLine, -1, {} };
        line.nChapter = ChapterOfKey(LineKey(sRawLine), &line.sField);
        aLines.append(line);
    }

    int nChapters = -1;
    int nChaptersLine = -1;
    for (int i = 0; i < aLines.size(); ++i) {
        if (LineKey(aLines.at(i).sText) == QLatin1String("chapters")) {
            bool bOk = false;
            const int n = aLines.at(i).sText.section(QLatin1Char('='), 1).trimmed().toInt(&bOk);
            nChapters = (bOk && n >= 0) ? n : -1;
            nChaptersLine = i;
        }
    }
    if (nChapters < 0)
        return true;            // empty or invalid: leave the file alone

    bool bChanged = false;
    for (SLine& line : aLines) {
        if (line.sText.endsWith(QLatin1Char('\r'))) {   // LF only
            line.sText.chop(1);
            bChanged = true;
        }
    }

    // ---- Remove chapters beyond N
    for (int i = aLines.size() - 1; i >= 0; --i) {
        if (aLines.at(i).nChapter > nChapters) {
            aLines.removeAt(i);
            if (i < nChaptersLine)
                --nChaptersLine;
            bChanged = true;
        }
    }

    auto linesOf = [&aLines](int nChapter) {
        QList<int> a;
        for (int i = 0; i < aLines.size(); ++i) {
            if (aLines.at(i).nChapter == nChapter)
                a.append(i);
        }
        return a;
    };
    auto isBlank = [&aLines](int i) { return i < 0 || i >= aLines.size() || aLines.at(i).sText.trimmed().isEmpty(); };

    // ---- Add missing entries of chapters 1..N
    for (int n = 1; n <= nChapters; ++n) {
        const QString sPrefix = QStringLiteral("ch%1_").arg(n);
        const QList<int> aChapterLines = linesOf(n);

        if (aChapterLines.isEmpty()) {
            // New block after the previous chapter or after "chapters="
            const QList<int> aPrevious = n > 1 ? linesOf(n - 1) : QList<int>();
            int nPos = aPrevious.isEmpty() ? nChaptersLine + 1 : aPrevious.last() + 1;
            QList<SLine> aBlock;
            aBlock << SLine();
            for (const QString& sField : s_aFields)
                aBlock << SLine{ sPrefix + sField + QLatin1Char('='), n, sField };
            if (!isBlank(nPos))
                aBlock << SLine();
            if (isBlank(nPos - 1))
                aBlock.removeFirst();   // there is already a blank line before it
            for (const SLine& line : std::as_const(aBlock))
                aLines.insert(nPos++, line);
            bChanged = true;
            continue;
        }

        // Insert each missing field after the preceding field of the same chapter (or before the first line)
        for (int f = 0; f < s_aFields.size(); ++f) {
            const QList<int> aCurrent = linesOf(n);
            QHash<QString, int> mapPos;
            for (int i : aCurrent)
                mapPos.insert(aLines.at(i).sField, i);
            if (mapPos.contains(s_aFields.at(f)))
                continue;
            int nPos = aCurrent.first();
            for (int g = f - 1; g >= 0; --g) {
                if (mapPos.contains(s_aFields.at(g))) {
                    nPos = mapPos.value(s_aFields.at(g)) + 1;
                    break;
                }
            }
            aLines.insert(nPos, SLine{ sPrefix + s_aFields.at(f) + QLatin1Char('='), n, s_aFields.at(f) });
            bChanged = true;
        }
    }

    if (!bChanged)
        return true;

    // Collapse consecutive blank lines (e.g. left over after removing a chapter block)
    for (int i = aLines.size() - 1; i > 0; --i) {
        if (isBlank(i) && isBlank(i - 1))
            aLines.removeAt(i);
    }

    QString sNew;
    for (const SLine& line : std::as_const(aLines))
        sNew += line.sText + QLatin1Char('\n');
    if (WriteText(sPath, sNew))
        return true;
    if (pErrors)
        pErrors->append(QObject::tr("Could not write file: \"%1\"").arg(sPath));
    return false;
}

QString FirstNonEmpty(std::initializer_list<QString> a)
{
    for (const QString& s : a) {
        if (!s.trimmed().isEmpty())
            return s.trimmed();
    }
    return {};
}

// Pages and metadata.conf of a CBZ: all image entries, wherever they are in the archive, naturally sorted
// by their path; metadata.conf is the one closest to the archive root (case-insensitive, as for the pages)
void LoadArchiveContents(SBook& book, QStringList* pErrors)
{
    QStringList aEntries;
    if (!CbzArchive::ListFiles(book.sBookPath, aEntries)) {
        if (pErrors)
            pErrors->append(QObject::tr("Could not read archive: \"%1\"").arg(book.sBookPath));
        return;
    }
    QString sMetaEntry;
    for (const QString& sEntry : std::as_const(aEntries)) {
        if (MangaLibrary::IsImageFile(sEntry))
            book.aPages.append(sEntry);
        else if (sEntry.section(QLatin1Char('/'), -1).compare(MangaLibrary::kMetaFileName, Qt::CaseInsensitive) == 0
                 && (sMetaEntry.isEmpty() || sEntry.count(QLatin1Char('/')) < sMetaEntry.count(QLatin1Char('/'))))
            sMetaEntry = sEntry;
    }
    std::sort(book.aPages.begin(), book.aPages.end(), MangaLibrary::PagePathLess);
    if (!sMetaEntry.isEmpty())
        book.sMetaPath = book.sBookPath + QLatin1Char('/') + sMetaEntry;
}

// Image files of a book folder, also in subfolders (paths relative to sBookPath), as in a CBZ. The depth is limited, so
// that a wrongly chosen Manga folder (e.g. the home directory) is not searched completely.
void CollectPages(const QString& sBookPath, const QString& sSubPath, int nDepth, QStringList& aPages)
{
    constexpr int kMaxDepth = 3;
    const QDir dir(sBookPath + QLatin1Char('/') + sSubPath);
    for (const QFileInfo& fi : dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::NoSort)) {
        const QString sPath = sSubPath + fi.fileName();
        if (fi.isDir()) {
            if (nDepth < kMaxDepth && !fi.isSymLink() && fi.fileName() != QLatin1String("__MACOSX"))
                CollectPages(sBookPath, sPath + QLatin1Char('/'), nDepth + 1, aPages);
        }
        else if (MangaLibrary::IsImageFile(sPath)) {
            aPages.append(sPath);
        }
    }
}

// sBookPath: book folder or CBZ file
SBook LoadBook(const QString& sMangaDir, const QString& sBookPath, QStringList* pErrors)
{
    const QFileInfo fiBook(sBookPath);
    const bool bArchive = fiBook.isFile();
    const QString sBookFolderName = bArchive ? fiBook.completeBaseName() : fiBook.fileName();   // CBZ: without ".cbz"
    const QString sAuthorFolderName = QFileInfo(fiBook.path()).fileName();

    SBook book;
    book.sBookPath = sBookPath;
    book.bArchive = bArchive;
    // With the extension of a CBZ, so that a folder and a CBZ of the same name do not share a thumbnail
    book.sThumbMarker = sAuthorFolderName + QLatin1Char('_') + fiBook.fileName();

    // ---- Pages
    if (bArchive) {
        LoadArchiveContents(book, pErrors);
    }
    else {
        CollectPages(sBookPath, {}, 0, book.aPages);
        std::sort(book.aPages.begin(), book.aPages.end(), MangaLibrary::PagePathLess);
    }

    // ---- metadata.conf: read it, or create it for an unpacked book at the level <Manga>/<Author>/<Book>. Only if there
    //      are images directly in the folder, so that a wrongly chosen Manga folder does not get files everywhere.
    //      Inside a CBZ it is only read (never created or updated); LoadArchiveContents has set book.sMetaPath.
    if (!bArchive) {
        const QString sMetaPath = sBookPath + QLatin1Char('/') + MangaLibrary::kMetaFileName;
        if (QFileInfo(sMetaPath).isFile()) {
            book.sMetaPath = sMetaPath;
            UpdateChapterEntries(sMetaPath, pErrors);
        }
        else if (QDir::cleanPath(QFileInfo(fiBook.path()).path()) == QDir::cleanPath(sMangaDir)
                 && std::any_of(book.aPages.cbegin(), book.aPages.cend(), [](const QString& s) { return !s.contains(QLatin1Char('/')); })) {
            if (WriteText(sMetaPath, GenerateMeta(sAuthorFolderName, sBookFolderName, book.aPages)))
                book.sMetaPath = sMetaPath;
            else if (pErrors)
                pErrors->append(QObject::tr("Could not create file: \"%1\"").arg(sMetaPath));
        }
    }
    if (!book.sMetaPath.isEmpty())
        book.meta = MangaLibrary::ReadMeta(book.sMetaPath);

    // ---- Display values: metadata.conf (English preferred), then the folder names (same rules as for a new file)
    QString sFolderDate, sFolderTitle;
    ParseFolderName(sBookFolderName, sFolderDate, sFolderTitle);
    book.sAuthor = FirstNonEmpty({ book.meta.sAuthor, book.meta.sAuthorOrig, sAuthorFolderName });
    book.sTitle  = FirstNonEmpty({ book.meta.sTitle, book.meta.sTitleOrig, sFolderTitle, sBookFolderName });
    book.sDate   = FirstNonEmpty({ book.meta.sDate, sFolderDate });

    // ---- Cover: "cover=" from the meta file; only if it is empty the first page.
    //      A cover that is given but not found stays empty (placeholder "Missing").
    if (!book.meta.sCover.isEmpty())
        book.sCoverPath = book.PagePath(book.meta.sCover);
    else if (!book.aPages.isEmpty())
        book.sCoverPath = sBookPath + QLatin1Char('/') + book.aPages.first();

    return book;
}

// '[' and ']' are replaced in the bookmarks file, in keys and values. Must match BookmarkEscape() in mkImageViewer.
QString BookmarkEscape(QString sText)
{
    return sText.replace(QLatin1Char('['), QLatin1Char('<')).replace(QLatin1Char(']'), QLatin1Char('>'));
}

} // namespace

QString FieldKey(EField eField)
{
    switch (eField) {
        case EField::None:   return QStringLiteral("|");
        case EField::Author: return QStringLiteral("Author");
        case EField::Title:  return QStringLiteral("Title");
        case EField::Series: return QStringLiteral("Series");
        case EField::Type:   return QStringLiteral("Type");
        case EField::Date:   return QStringLiteral("Date");
        case EField::DateYM: return QStringLiteral("DateYM");
    }
    return {};
}

EField FieldFromKey(const QString& sKey, EField eFallback)
{
    for (EField e : { EField::None, EField::Author, EField::Title, EField::Series, EField::Type, EField::Date, EField::DateYM }) {
        if (FieldKey(e) == sKey)
            return e;
    }
    return eFallback;
}

QString SBook::Field(EField eField) const
{
    switch (eField) {
        case EField::None:   return {};
        case EField::Author: return sAuthor;
        case EField::Title:  return sTitle;
        case EField::Series: return meta.sSeries;
        case EField::Type:   return meta.sType;
        case EField::Date:
        case EField::DateYM: return sDate;
    }
    return {};
}

QString SBook::PagePath(const QString& sBaseName) const
{
    for (const QString& sPage : aPages) {
        if (QFileInfo(sPage).completeBaseName().compare(sBaseName, Qt::CaseInsensitive) == 0)
            return sBookPath + QLatin1Char('/') + sPage;
    }
    return {};
}

QString SBook::ChapterCoverPath(int nChapter) const
{
    if (nChapter < 0 || nChapter >= meta.aChapters.size())
        return {};
    // Only an empty chN_cover falls back to chN_start; a page that is given but not found stays empty
    // (shown as placeholder "Missing", so that typos in metadata.conf are visible)
    const SChapter& ch = meta.aChapters.at(nChapter);
    return PagePath(ch.sCover.isEmpty() ? ch.sStart : ch.sCover);
}

namespace MangaLibrary {

const QString kMetaFileName = QStringLiteral("metadata.conf");

QList<SBook> Load(const QString& sMangaDir, QStringList* pErrors)
{
    // Collect all book folders and CBZ files and sort them naturally by full path
    QStringList aFolders;
    for (const QString& sAuthor : SortedEntries(sMangaDir, QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (sAuthor.startsWith(QLatin1Char('_')))
            continue;
        const QString sAuthorPath = sMangaDir + QLatin1Char('/') + sAuthor;
        for (const QString& sBook : SortedEntries(sAuthorPath, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)) {
            if (sBook.startsWith(QLatin1Char('_')))     // ignore folders (and CBZ files) starting with "_"
                continue;
            const QString sBookPath = sAuthorPath + QLatin1Char('/') + sBook;
            if (QFileInfo(sBookPath).isDir() || CbzArchive::IsArchiveFile(sBook))
                aFolders.append(sBookPath);
        }
    }

    QList<SBook> aBooks;
    aBooks.reserve(aFolders.size());
    for (const QString& sFolder : std::as_const(aFolders))
        aBooks.append(LoadBook(sMangaDir, sFolder, pErrors));
    return aBooks;
}

bool AddMetaToUnpacked(const SBook& archive, const QString& sBookPath)
{
    const QString sMetaPath = sBookPath + QLatin1Char('/') + kMetaFileName;
    if (QFileInfo::exists(sMetaPath))
        return true;
    if (!archive.sMetaPath.isEmpty())
        return WriteText(sMetaPath, ReadText(archive.sMetaPath));
    const QFileInfo fi(sBookPath);
    return WriteText(sMetaPath, GenerateMeta(QFileInfo(fi.path()).fileName(), fi.fileName(), archive.aPages));
}

QString BookmarkPath(const SBook& book, QString* pPage)
{
    const QString sFile = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                          + QStringLiteral("/mkProjects/mkImageViewer_bookmarks.conf");
    if (!QFileInfo::exists(sFile))
        return {};

    // Key: name of the folder or CBZ without language tag. Must match BookmarkKeyName() in mkImageViewer (MainWindow.cpp).
    static const QRegularExpression s_reLangTag(QStringLiteral(R"(\s+\[(en|de|ch|ko)\]$)"), QRegularExpression::CaseInsensitiveOption);
    const QFileInfo fiBook(book.sBookPath);
    QString sKey = book.bArchive ? fiBook.completeBaseName() : fiBook.fileName();
    sKey = BookmarkEscape(sKey.remove(s_reLangTag));

    const QSettings bookmarks(sFile, QSettings::IniFormat);
    const QString sValue = BookmarkEscape(bookmarks.value(QStringLiteral("Bookmarks/") + sKey).toString());
    if (sValue.isEmpty())
        return {};

    // A folder and a CBZ of the same name share the key, but the value shows which one is meant:
    // the page number (starting at 1) for a CBZ, the file name of the image for a folder
    if (book.bArchive) {
        bool bOk = false;
        if (sValue.toInt(&bOk) <= 0 || !bOk)
            return {};
        if (pPage)
            *pPage = sValue;
        return book.sBookPath;
    }
    for (const QString& sPage : book.aPages) {
        if (BookmarkEscape(sPage) == sValue) {
            const QString sPath = book.sBookPath + QLatin1Char('/') + sPage;
            if (!QFileInfo::exists(sPath))
                return {};
            if (pPage)
                *pPage = QFileInfo(sPage).completeBaseName();
            return sPath;
        }
    }
    return {};
}

SBookMeta ReadMeta(const QString& sMetaPath)
{
    SBookMeta meta;
    if (sMetaPath.isEmpty())
        return meta;

    static const QRegularExpression s_reChapter(QStringLiteral(R"(^ch(\d+)_(start|cover|title_orig|title)$)"));
    QMap<int, SChapter> mapChapters;
    int nChapters = -1;

    const QStringList aLines = ReadText(sMetaPath).split(QLatin1Char('\n'));
    for (const QString& sRawLine : aLines) {
        const QString sLine = sRawLine.trimmed();
        const qsizetype nPos = sLine.indexOf(QLatin1Char('='));
        if (nPos <= 0 || sLine.startsWith(QLatin1Char(';')) || sLine.startsWith(QLatin1Char('#')))
            continue;
        const QString sKey = sLine.left(nPos).trimmed().toLower();
        const QString sValue = sLine.mid(nPos + 1).trimmed();

        if      (sKey == QLatin1String("author_orig")) meta.sAuthorOrig = sValue;
        else if (sKey == QLatin1String("author"))      meta.sAuthor = sValue;
        else if (sKey == QLatin1String("title_orig"))  meta.sTitleOrig = sValue;
        else if (sKey == QLatin1String("title"))       meta.sTitle = sValue;
        else if (sKey == QLatin1String("series_orig")) meta.sSeriesOrig = sValue;
        else if (sKey == QLatin1String("series"))      meta.sSeries = sValue;
        else if (sKey == QLatin1String("type"))        meta.sType = sValue;
        else if (sKey == QLatin1String("date"))        meta.sDate = sValue;
        else if (sKey == QLatin1String("cover"))       meta.sCover = sValue;
        else if (sKey == QLatin1String("chapters")) {
            bool bOk = false;
            const int n = sValue.toInt(&bOk);
            nChapters = (bOk && n >= 0) ? n : -1;     // empty: no limit
        }
        else if (const QRegularExpressionMatch m = s_reChapter.match(sKey); m.hasMatch()) {
            const int nNumber = m.captured(1).toInt();
            if (nNumber < 1)
                continue;       // chapter numbers start at 1
            SChapter& ch = mapChapters[nNumber];
            ch.nNumber = nNumber;
            const QString sField = m.captured(2);
            if      (sField == QLatin1String("start"))      ch.sStart = sValue;
            else if (sField == QLatin1String("cover"))      ch.sCover = sValue;
            else if (sField == QLatin1String("title_orig")) ch.sTitleOrig = sValue;
            else                                            ch.sTitle = sValue;
        }
    }

    // "chapters=" limits the list, if given (chapter numbers start at 1)
    for (auto it = mapChapters.cbegin(); it != mapChapters.cend(); ++it) {
        if (nChapters >= 0 && it.key() > nChapters)
            break;
        meta.aChapters.append(it.value());
    }
    return meta;
}

bool IsImageFile(const QString& sFileName)
{
    static const QSet<QString> s_setExt = [] {
        QSet<QString> set;
        for (const QByteArray& ba : QImageReader::supportedImageFormats())
            set.insert(QString::fromLatin1(ba).toLower());
        set.remove(QStringLiteral("pdf"));      // reported if the Qt PDF module is installed, but not a page image
        return set;
    }();
    return s_setExt.contains(QFileInfo(sFileName).suffix().toLower());
}

int CompareLogical(const QString& s1, const QString& s2)
{
    return LogicalCollator().compare(s1, s2);
}

bool PagePathLess(const QString& sPath, const QString& sOther)
{
    // Some Windows tools store "\" as separator
    const auto findSeparator = [](const QString& s, qsizetype nFrom) {
        while (nFrom < s.size() && s[nFrom] != QLatin1Char('/') && s[nFrom] != QLatin1Char('\\'))
            ++nFrom;
        return nFrom;
    };
    qsizetype nStart = 0, nOtherStart = 0;
    for (;;) {
        const qsizetype nEnd = findSeparator(sPath, nStart);
        const qsizetype nOtherEnd = findSeparator(sOther, nOtherStart);
        const bool bIsFile = nEnd == sPath.size();
        const bool bOtherIsFile = nOtherEnd == sOther.size();
        if (bIsFile != bOtherIsFile)
            return bIsFile;    // the files of a folder precede its subfolders
        const QString sName = sPath.mid(nStart, nEnd - nStart);
        const QString sOtherName = sOther.mid(nOtherStart, nOtherEnd - nOtherStart);
        if (bIsFile || sName != sOtherName) {
            const int nByName = CompareLogical(sName, sOtherName);
            return nByName != 0 ? nByName < 0 : sName < sOtherName;
        }
        nStart = nEnd + 1;
        nOtherStart = nOtherEnd + 1;
    }
}

} // namespace MangaLibrary
