#include "clipboardfiles.h"

#include <Limelight.h>
#include "SDL_compat.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QtEndian>

// This is far more than anybody copies on purpose, but it keeps
// a huge directory tree from stalling us.
#define MAX_ENTRIES 10000

static bool appendEntry(QByteArray& content, qint64 maxLength, uint8_t type,
                        const QString& relativePath, const QFileInfo& info)
{
    // Windows expects composed characters in file names, while macOS decomposes them
    QByteArray path = relativePath.normalized(QString::NormalizationForm_C).toUtf8();
    if (path.isEmpty() || path.size() > UINT16_MAX) {
        return false;
    }

    qint64 size = type == LI_CLIPBOARD_ENTRY_FILE ? info.size() : 0;
    if (content.size() + (qint64)sizeof(LI_CLIPBOARD_FILE_ENTRY) + path.size() + size > maxLength) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Copied files are too large to share");
        return false;
    }

    LI_CLIPBOARD_FILE_ENTRY entry = {};
    entry.type = type;
    entry.pathLength = qToLittleEndian((quint16)path.size());
    entry.size = qToLittleEndian((quint64)size);
    entry.modifiedTime = qToLittleEndian((qint64)info.lastModified().toSecsSinceEpoch());

    content.append((const char*)&entry, sizeof(entry));
    content.append(path);

    if (type == LI_CLIPBOARD_ENTRY_FILE) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Failed to read copied file: %s",
                        qPrintable(file.errorString()));
            return false;
        }

        // The file may have changed since we looked at its size
        QByteArray data = file.read(size);
        if (data.size() != size) {
            return false;
        }

        content.append(data);
    }

    return true;
}

bool ClipboardFiles::pack(const QStringList& paths, qint64 maxLength, QByteArray& content)
{
    QSet<QString> topLevelNames;
    int entries = 0;

    content.clear();

    for (const QString& path : paths) {
        QFileInfo info(path);

        // Links would point to nowhere on the other side
        if (info.isSymLink() || !info.exists()) {
            continue;
        }

        // Files from different directories may have the same name
        QString name = info.fileName();
        for (int i = 2; topLevelNames.contains(name.toLower()); i++) {
            name = QString("%1 (%2)").arg(info.completeBaseName()).arg(i);
            if (!info.suffix().isEmpty()) {
                name += "." + info.suffix();
            }
        }
        topLevelNames.insert(name.toLower());

        if (!info.isDir()) {
            if (++entries > MAX_ENTRIES || !appendEntry(content, maxLength, LI_CLIPBOARD_ENTRY_FILE, name, info)) {
                content.clear();
                return false;
            }
            continue;
        }

        if (++entries > MAX_ENTRIES || !appendEntry(content, maxLength, LI_CLIPBOARD_ENTRY_DIRECTORY, name, info)) {
            content.clear();
            return false;
        }

        QDir directory(info.filePath());
        QDirIterator it(info.filePath(),
                        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();

            QFileInfo childInfo = it.fileInfo();
            if (childInfo.isSymLink()) {
                continue;
            }

            QString childPath = name + "/" + directory.relativeFilePath(childInfo.filePath());
            uint8_t type = childInfo.isDir() ? LI_CLIPBOARD_ENTRY_DIRECTORY : LI_CLIPBOARD_ENTRY_FILE;
            if (++entries > MAX_ENTRIES || !appendEntry(content, maxLength, type, childPath, childInfo)) {
                content.clear();
                return false;
            }
        }
    }

    return !content.isEmpty();
}

// The paths come from the other side, so we must not let them leave our directory
static bool isSafeRelativePath(const QString& path)
{
    if (path.isEmpty() || path.contains(QChar('\0')) || path.contains('\\')) {
        return false;
    }

    const QStringList components = path.split('/');
    for (const QString& component : components) {
        if (component.isEmpty() || component == "." || component == "..") {
            return false;
        }
    }

    return true;
}

static bool unpackEntries(const QByteArray& content, const QDir& directory, QStringList& topLevelPaths)
{
    qint64 offset = 0;
    int entries = 0;

    while (offset < content.size()) {
        LI_CLIPBOARD_FILE_ENTRY entry;
        if (content.size() - offset < (qint64)sizeof(entry) || ++entries > MAX_ENTRIES) {
            return false;
        }
        memcpy(&entry, content.constData() + offset, sizeof(entry));
        offset += sizeof(entry);

        quint16 pathLength = qFromLittleEndian(entry.pathLength);
        quint64 size = qFromLittleEndian(entry.size);
        if (pathLength > content.size() - offset || size > (quint64)(content.size() - offset - pathLength)) {
            return false;
        }

        QString path = QString::fromUtf8(content.constData() + offset, pathLength);
        offset += pathLength;
        if (!isSafeRelativePath(path)) {
            return false;
        }

        QString targetPath = directory.filePath(path);
        if (entry.type == LI_CLIPBOARD_ENTRY_DIRECTORY) {
            if (size != 0 || !directory.mkpath(path)) {
                return false;
            }
        }
        else if (entry.type == LI_CLIPBOARD_ENTRY_FILE) {
            if (!QFileInfo(targetPath).dir().mkpath(".")) {
                return false;
            }

            QFile file(targetPath);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                    file.write(content.constData() + offset, (qint64)size) != (qint64)size) {
                return false;
            }
            offset += size;

            file.setFileTime(QDateTime::fromSecsSinceEpoch(qFromLittleEndian(entry.modifiedTime)),
                             QFileDevice::FileModificationTime);
        }
        else {
            return false;
        }

        QString topLevelPath = directory.filePath(path.section('/', 0, 0));
        if (!topLevelPaths.contains(topLevelPath)) {
            topLevelPaths.append(topLevelPath);
        }
    }

    return !topLevelPaths.isEmpty();
}

bool ClipboardFiles::unpack(const QByteArray& content, const QString& directory, QStringList& topLevelPaths)
{
    QDir targetDirectory(directory);

    topLevelPaths.clear();

    if (!targetDirectory.mkpath(".")) {
        return false;
    }

    if (!unpackEntries(content, targetDirectory, topLevelPaths)) {
        // Don't leave half of the files behind
        targetDirectory.removeRecursively();
        topLevelPaths.clear();
        return false;
    }

    return true;
}
