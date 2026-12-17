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
// Identical text is not sent back to the host during this time.
#define HOST_TEXT_ECHO_MS 2000

// The clipboard is checked this often for changes while the stream window has focus
#define POLL_INTERVAL_MS 500

ClipboardSync::ClipboardSync()
    : m_Active(false),
      m_Focused(false),
      m_FocusLostTicks(0),
      m_NextPollTicks(0),
      m_HasSyncedChangeCount(false),
      m_SyncedChangeCount(0),
      m_AppliedHostTextTicks(0),
      m_PendingHostTextSensitive(false),
      m_HasPendingHostText(false)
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
    m_AppliedHostText.clear();

    QMutexLocker locker(&m_PendingHostTextLock);
    m_PendingHostText.clear();
    m_HasPendingHostText = false;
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
        QMutexLocker locker(&m_PendingHostTextLock);
        m_PendingHostText.clear();
        m_HasPendingHostText = false;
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

    applyHostText();

    if (m_Focused) {
        sendLocalText();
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

void ClipboardSync::queueHostText(const QByteArray& text, bool sensitive)
{
    QMutexLocker locker(&m_PendingHostTextLock);
    m_PendingHostText = text;
    m_PendingHostTextSensitive = sensitive;
    m_HasPendingHostText = true;
}

void ClipboardSync::applyHostText()
{
    QByteArray text;
    bool sensitive;

    // Don't let the host replace what the user copies while working in other
    // windows. The text is kept until the stream window gets the focus back.
    if (!m_Focused && SDL_TICKS_PASSED(SDL_GetTicks(), m_FocusLostTicks + FOCUS_LOSS_GRACE_MS)) {
        return;
    }

    {
        QMutexLocker locker(&m_PendingHostTextLock);
        if (!m_HasPendingHostText) {
            return;
        }

        text = m_PendingHostText;
        sensitive = m_PendingHostTextSensitive;
        m_PendingHostText.clear();
        m_HasPendingHostText = false;
    }

    // Windows uses CRLF line endings
    text.replace("\r\n", "\n");

    if (!writeText(text, sensitive)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Failed to set clipboard text from host");
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Clipboard text received from host (%d bytes)",
                (int)text.size());

    // The host already knows this content, so don't send it back
    m_SyncedChangeCount = getChangeCount();
    m_HasSyncedChangeCount = true;
    m_AppliedHostText = text;
    m_AppliedHostTextTicks = SDL_GetTicks();
}

void ClipboardSync::sendLocalText()
{
    QByteArray text;
    bool sensitive = false;

    quint64 changeCount = getChangeCount();
    if (m_HasSyncedChangeCount && changeCount == m_SyncedChangeCount) {
        return;
    }

    // We only try once for each clipboard change
    m_SyncedChangeCount = changeCount;
    m_HasSyncedChangeCount = true;

    // Images, files and other content without a text representation are not shared
    if (!readText(text, sensitive) || text.isEmpty()) {
        return;
    }

    if (isRecentHostText(text)) {
        return;
    }

    if (text.size() > LI_CLIPBOARD_MAX_LENGTH) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Clipboard text is too long to send to host (%d bytes)",
                    (int)text.size());
        return;
    }

    int err = LiSendClipboardData(LI_CLIPBOARD_FORMAT_TEXT,
                                  sensitive ? LI_CLIPBOARD_FLAG_SENSITIVE : 0,
                                  (const uint8_t*)text.constData(),
                                  (unsigned int)text.size());
    if (err != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Failed to send clipboard text to host: %d",
                    err);
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Clipboard text sent to host (%d bytes)",
                (int)text.size());
}

bool ClipboardSync::isRecentHostText(const QByteArray& text)
{
    return !m_AppliedHostText.isEmpty() &&
           !SDL_TICKS_PASSED(SDL_GetTicks(), m_AppliedHostTextTicks + HOST_TEXT_ECHO_MS) &&
           text == m_AppliedHostText;
}

// macOS uses NSPasteboard in clipboardsync_mac.mm
#ifndef Q_OS_DARWIN

quint64 ClipboardSync::getChangeCount()
{
#ifdef Q_OS_WIN32
    return GetClipboardSequenceNumber();
#else
    // SDL doesn't tell us whether the clipboard changed, so we use the text itself
    QByteArray text;
    bool sensitive;
    return readText(text, sensitive) ? qHash(text) + 1 : 0;
#endif
}

bool ClipboardSync::readText(QByteArray& text, bool& sensitive)
{
    if (!SDL_HasClipboardText()) {
        return false;
    }

    char* clipboardText = SDL_GetClipboardText();
    if (clipboardText == nullptr) {
        return false;
    }

    text = QByteArray(clipboardText);
    sensitive = false;

    // SDL_GetClipboardText() allocates, so we must free
    SDL_free(clipboardText);
    return true;
}

bool ClipboardSync::writeText(const QByteArray& text, bool)
{
    return SDL_SetClipboardText(text.constData()) == 0;
}

#endif
