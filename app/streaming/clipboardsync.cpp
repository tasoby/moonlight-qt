#include "clipboardsync.h"

#include <Limelight.h>

#ifdef Q_OS_WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

// Content from the host is still applied for this long after the stream window
// lost focus. It most likely belongs to something that the user copied on the
// host right before switching to another window.
#define FOCUS_LOSS_GRACE_MS 2000

// Clipboard managers may rewrite the content that we just placed on the clipboard.
// Identical content is not sent back to the host during this time.
#define HOST_CONTENT_ECHO_MS 2000

// The clipboard is checked this often for changes while the stream window has focus
#define POLL_INTERVAL_MS 500

ClipboardSync::ClipboardSync()
    : m_Active(false),
      m_Focused(false),
      m_FocusLostTicks(0),
      m_NextPollTicks(0),
      m_HasSyncedChangeCount(false),
      m_SyncedChangeCount(0),
      m_AppliedHostFormat(0),
      m_AppliedHostTicks(0),
      m_PendingHostFormat(0),
      m_PendingHostSensitive(false),
      m_HasPendingHostContent(false)
{
}

void ClipboardSync::start()
{
    m_Active = true;
    m_Focused = false;
    m_FocusLostTicks = SDL_GetTicks() - FOCUS_LOSS_GRACE_MS;
    m_NextPollTicks = SDL_GetTicks();

    // The host doesn't know our clipboard content yet
    m_HasSyncedChangeCount = false;
    m_AppliedHostData.clear();

    QMutexLocker locker(&m_PendingHostLock);
    m_PendingHostData.clear();
    m_HasPendingHostContent = false;
}

void ClipboardSync::stop()
{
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
    m_FocusLostTicks = SDL_GetTicks();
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
}

void ClipboardSync::queueHostContent(int format, const QByteArray& data, bool sensitive)
{
    QMutexLocker locker(&m_PendingHostLock);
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

    // Don't let the host replace what the user copies while working in other
    // windows. The content is kept until the stream window gets the focus back.
    if (!m_Focused && SDL_TICKS_PASSED(SDL_GetTicks(), m_FocusLostTicks + FOCUS_LOSS_GRACE_MS)) {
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

    if (format == LI_CLIPBOARD_FORMAT_TEXT) {
        // Windows uses CRLF line endings
        data.replace("\r\n", "\n");
    }
    else if (!data.startsWith("\x89PNG\r\n\x1a\n")) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ignoring invalid clipboard image from host");
        return;
    }

    if (!writeContent(format, data, sensitive)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Failed to set clipboard content from host");
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Clipboard %s received from host (%d bytes)",
                format == LI_CLIPBOARD_FORMAT_TEXT ? "text" : "image",
                (int)data.size());

    // The host already knows this content, so don't send it back
    m_SyncedChangeCount = getChangeCount();
    m_HasSyncedChangeCount = true;
    m_AppliedHostFormat = format;
    m_AppliedHostData = data;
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

    // Files and other content without a text or image representation are not shared
    if (!readContent(format, data, sensitive) || data.isEmpty()) {
        return;
    }

    if (isRecentHostContent(format, data)) {
        return;
    }

    const char* formatName = format == LI_CLIPBOARD_FORMAT_TEXT ? "text" : "image";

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
}

bool ClipboardSync::isRecentHostContent(int format, const QByteArray& data)
{
    return !m_AppliedHostData.isEmpty() &&
           !SDL_TICKS_PASSED(SDL_GetTicks(), m_AppliedHostTicks + HOST_CONTENT_ECHO_MS) &&
           format == m_AppliedHostFormat &&
           data == m_AppliedHostData;
}

// macOS uses NSPasteboard in clipboardsync_mac.mm
#ifndef Q_OS_DARWIN

// SDL only gives us access to text, so images are not shared on these platforms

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
