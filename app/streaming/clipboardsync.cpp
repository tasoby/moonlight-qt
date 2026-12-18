#include "clipboardsync.h"
#include "clipboardfiles.h"

#include <Limelight.h>

#include <QDir>

#ifdef Q_OS_WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

// Clipboard managers may rewrite the content that we just placed on the clipboard.
// Identical content is not sent back to the host during this time.
#define HOST_CONTENT_ECHO_MS 2000

// The clipboard is checked this often for changes while the stream window has focus
#define POLL_INTERVAL_MS 500

// We only remember small content from the host to recognize it later
#define MAX_REMEMBERED_HOST_CONTENT (1024 * 1024)

static const char* getFormatName(int format)
{
    switch (format) {
    case LI_CLIPBOARD_FORMAT_TEXT:
        return "text";
    case LI_CLIPBOARD_FORMAT_PNG:
        return "image";
    default:
        return "files";
    }
}

ClipboardSync::ClipboardSync()
    : m_Active(false),
      m_Focused(false),
      m_NextPollTicks(0),
      m_OverlayManager(nullptr),
      m_TransferWasActive(false),
      m_TransferNoticeShown(false),
      m_HasSyncedChangeCount(false),
      m_SyncedChangeCount(0),
      m_HostHasSentContent(false),
      m_SentFormat(0),
      m_SentSize(0),
      m_SentHash(0),
      m_AppliedHostFormat(0),
      m_AppliedHostTicks(0),
      m_PendingHostFormat(0),
      m_PendingHostSensitive(false),
      m_HasPendingHostContent(false),
      m_HostClipboardChanged(false)
{
}

void ClipboardSync::start(Overlay::OverlayManager* overlayManager)
{
    m_Active = true;
    m_Focused = false;
    m_NextPollTicks = SDL_GetTicks();
    m_OverlayManager = overlayManager;
    m_TransferWasActive = false;
    m_TransferNoticeShown = false;

    // Files from an earlier stream are not needed anymore
    removeFilesDirectory();

    // The host doesn't know our clipboard content yet
    m_HasSyncedChangeCount = false;
    m_HostHasSentContent = false;
    m_AppliedHostData.clear();

    QMutexLocker locker(&m_PendingHostLock);
    m_PendingHostData.clear();
    m_HasPendingHostContent = false;
    m_HostClipboardChanged = false;
}

void ClipboardSync::stop()
{
    if (m_TransferNoticeShown) {
        m_OverlayManager->setOverlayState(Overlay::OverlayStatusUpdate, false);
        m_TransferNoticeShown = false;
    }

    m_Active = false;
}

void ClipboardSync::notifyFocusGained()
{
    if (!m_Active) {
        return;
    }

    m_Focused = true;

    // Anything copied locally while the user was away from the stream is
    // newer than what the host sent us during that time.
    if (!m_HasSyncedChangeCount || getChangeCount() != m_SyncedChangeCount) {
        QMutexLocker locker(&m_PendingHostLock);
        m_PendingHostData.clear();
        m_HasPendingHostContent = false;
    }

    update();
}

void ClipboardSync::notifyFocusLost()
{
    if (!m_Active) {
        return;
    }

    m_Focused = false;

    // The user is probably about to paste something from the host
    // somewhere else, so ask for the content that it is holding back.
    LiRequestClipboardData();
}

void ClipboardSync::update()
{
    if (!m_Active) {
        return;
    }

    applyHostContent();

    if (m_Focused) {
        sendLocalContent();
    }
}

void ClipboardSync::poll()
{
    if (!m_Active || !SDL_TICKS_PASSED(SDL_GetTicks(), m_NextPollTicks)) {
        return;
    }

    m_NextPollTicks = SDL_GetTicks() + POLL_INTERVAL_MS;
    update();
    updateTransferNotice();
}

void ClipboardSync::updateTransferNotice()
{
    bool transferActive = LiIsClipboardTransferActive();

    // Most transfers are over before anybody could read a notice,
    // so we only show it if a transfer spans two polls.
    if (transferActive && m_TransferWasActive && !m_TransferNoticeShown &&
            !m_OverlayManager->isOverlayEnabled(Overlay::OverlayStatusUpdate)) {
        m_OverlayManager->updateOverlayText(Overlay::OverlayStatusUpdate, "Transferring clipboard...");
        m_OverlayManager->setOverlayState(Overlay::OverlayStatusUpdate, true);
        m_TransferNoticeShown = true;
    }
    else if (!transferActive && m_TransferNoticeShown) {
        m_OverlayManager->setOverlayState(Overlay::OverlayStatusUpdate, false);
        m_TransferNoticeShown = false;
    }

    m_TransferWasActive = transferActive;
}

void ClipboardSync::queueHostContent(int format, const QByteArray& data, bool sensitive)
{
    QMutexLocker locker(&m_PendingHostLock);

    // Whatever we sent to the host before is not on its clipboard anymore
    m_HostClipboardChanged = true;

    if (format == LI_CLIPBOARD_FORMAT_NONE) {
        // The host only tells us about the change. This also means that it
        // won't finish sending the content that it was sending before.
        return;
    }

    m_PendingHostFormat = format;
    m_PendingHostData = data;
    m_PendingHostSensitive = sensitive;
    m_HasPendingHostContent = true;
}

void ClipboardSync::applyHostContent()
{
    int format;
    QByteArray data;
    bool sensitive;

    // Don't let the host replace what the user copied while working in other
    // windows. The content is kept until the stream window gets the focus back.
    if (!m_Focused && m_HasSyncedChangeCount && getChangeCount() != m_SyncedChangeCount) {
        return;
    }

    {
        QMutexLocker locker(&m_PendingHostLock);
        if (!m_HasPendingHostContent) {
            return;
        }

        format = m_PendingHostFormat;
        data = m_PendingHostData;
        sensitive = m_PendingHostSensitive;
        m_PendingHostData.clear();
        m_HasPendingHostContent = false;
    }

    bool written;
    if (format == LI_CLIPBOARD_FORMAT_FILES) {
        QStringList paths;

        // The clipboard only refers to the files, so we have to keep them
        // until other content from the host replaces them.
        removeFilesDirectory();
        written = ClipboardFiles::unpack(data, getFilesDirectory(), paths) && writeFiles(paths);
        if (!written) {
            removeFilesDirectory();
        }
    }
    else {
        if (format == LI_CLIPBOARD_FORMAT_TEXT) {
            // Windows uses CRLF line endings
            data.replace("\r\n", "\n");
        }
        else if (!data.startsWith("\x89PNG\r\n\x1a\n")) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Ignoring invalid clipboard image from host");
            return;
        }

        written = writeContent(format, data, sensitive);
    }

    if (!written) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Failed to set clipboard content from host");
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Clipboard %s received from host (%d bytes)",
                getFormatName(format),
                (int)data.size());

    // The host already knows this content, so don't send it back
    m_SyncedChangeCount = getChangeCount();
    m_HasSyncedChangeCount = true;
    m_AppliedHostFormat = format;
    m_AppliedHostData = data.size() <= MAX_REMEMBERED_HOST_CONTENT ? data : QByteArray();
    m_AppliedHostTicks = SDL_GetTicks();
}

void ClipboardSync::sendLocalContent()
{
    int format = 0;
    QByteArray data;
    bool sensitive = false;

    quint64 changeCount = getChangeCount();
    if (m_HasSyncedChangeCount && changeCount == m_SyncedChangeCount) {
        return;
    }

    // We only try once for each clipboard change
    m_SyncedChangeCount = changeCount;
    m_HasSyncedChangeCount = true;

    // Copied files are shared with their content. Otherwise we look for text or an image.
    QStringList paths;
    if (readFiles(paths)) {
        // The host doesn't need the files back that it sent us
        bool fromHost = true;
        for (const QString& path : paths) {
            fromHost = fromHost && path.startsWith(getFilesDirectory() + "/");
        }
        if (fromHost) {
            return;
        }

        format = LI_CLIPBOARD_FORMAT_FILES;
        if (!ClipboardFiles::pack(paths, LI_CLIPBOARD_MAX_LENGTH, data)) {
            return;
        }
    }
    else if (!readContent(format, data, sensitive) || data.isEmpty()) {
        return;
    }

    if (isRecentHostContent(format, data)) {
        return;
    }

    // Some applications keep writing the same content to the clipboard, for example
    // dictation tools. There is no point in sending it again while the host still has it.
    {
        QMutexLocker locker(&m_PendingHostLock);
        if (m_HostClipboardChanged) {
            m_HostHasSentContent = false;
            m_HostClipboardChanged = false;
        }
    }

    size_t hash = qHash(data);
    if (m_HostHasSentContent && format == m_SentFormat && data.size() == m_SentSize && hash == m_SentHash) {
        return;
    }

    const char* formatName = getFormatName(format);

    if (data.size() > LI_CLIPBOARD_MAX_LENGTH) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Clipboard %s is too large to send to host (%d bytes)",
                    formatName,
                    (int)data.size());
        return;
    }

    int err = LiSendClipboardData((uint8_t)format,
                                  sensitive ? LI_CLIPBOARD_FLAG_SENSITIVE : 0,
                                  (const uint8_t*)data.constData(),
                                  (unsigned int)data.size());
    if (err != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Failed to send clipboard %s to host: %d",
                    formatName,
                    err);
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Clipboard %s sent to host (%d bytes)",
                formatName,
                (int)data.size());

    m_HostHasSentContent = true;
    m_SentFormat = format;
    m_SentSize = data.size();
    m_SentHash = hash;
}

bool ClipboardSync::isRecentHostContent(int format, const QByteArray& data)
{
    return !m_AppliedHostData.isEmpty() &&
           !SDL_TICKS_PASSED(SDL_GetTicks(), m_AppliedHostTicks + HOST_CONTENT_ECHO_MS) &&
           format == m_AppliedHostFormat &&
           data == m_AppliedHostData;
}

QString ClipboardSync::getFilesDirectory()
{
    return QDir::temp().filePath("Moonlight-clipboard");
}

void ClipboardSync::removeFilesDirectory()
{
    QDir(getFilesDirectory()).removeRecursively();
}

// macOS uses NSPasteboard in clipboardsync_mac.mm
#ifndef Q_OS_DARWIN

// SDL only gives us access to text, so images and files are not shared on these platforms

bool ClipboardSync::readFiles(QStringList&)
{
    return false;
}

bool ClipboardSync::writeFiles(const QStringList&)
{
    return false;
}

quint64 ClipboardSync::getChangeCount()
{
#ifdef Q_OS_WIN32
    return GetClipboardSequenceNumber();
#else
    // SDL doesn't tell us whether the clipboard changed, so we use the text itself
    int format;
    QByteArray text;
    bool sensitive;
    return readContent(format, text, sensitive) ? qHash(text) + 1 : 0;
#endif
}

bool ClipboardSync::readContent(int& format, QByteArray& data, bool& sensitive)
{
    if (!SDL_HasClipboardText()) {
        return false;
    }

    char* clipboardText = SDL_GetClipboardText();
    if (clipboardText == nullptr) {
        return false;
    }

    format = LI_CLIPBOARD_FORMAT_TEXT;
    data = QByteArray(clipboardText);
    sensitive = false;

    // SDL_GetClipboardText() allocates, so we must free
    SDL_free(clipboardText);
    return true;
}

bool ClipboardSync::writeContent(int format, const QByteArray& data, bool)
{
    if (format != LI_CLIPBOARD_FORMAT_TEXT) {
        return false;
    }

    return SDL_SetClipboardText(data.constData()) == 0;
}

#endif
