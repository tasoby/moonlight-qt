#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

// Converts files and directories to and from LI_CLIPBOARD_FORMAT_FILES
// clipboard content (see Limelight.h for the layout).
namespace ClipboardFiles
{
    // Packs the files and directories into content. This fails if they
    // can't be read or if the content would exceed the maximum length.
    bool pack(const QStringList& paths, qint64 maxLength, QByteArray& content);

    // Unpacks content into the directory and returns the paths of the top-level
    // files and directories. Nothing is left in the directory if this fails.
    bool unpack(const QByteArray& content, const QString& directory, QStringList& topLevelPaths);
}
