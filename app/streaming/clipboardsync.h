#pragma once

#include <QByteArray>
#include <QMutex>

#include "SDL_compat.h"

// Shares text and images on the local clipboard with the host and vice versa.
//
// Local content is sent to the host when the stream window has focus. Content
// from the host is placed on the local clipboard as soon as it arrives.
class ClipboardSync
{
public:
    ClipboardSync();

    // These functions must be called on the main thread
    void start();
    void stop();
    void notifyFocusGained();
    void notifyFocusLost();
    void update();
    void poll();

    // This function may be called on any thread. The format is one
    // of the LI_CLIPBOARD_FORMAT_* values.
    void queueHostContent(int format, const QByteArray& data, bool sensitive);

private:
    void applyHostContent();
    void sendLocalContent();

    bool isRecentHostContent(int format, const QByteArray& data);

    // Platform-specific clipboard access. Text is UTF-8 encoded and images
    // are PNG encoded. Text is preferred if the clipboard has both.
    static quint64 getChangeCount();
    static bool readContent(int& format, QByteArray& data, bool& sensitive);
    static bool writeContent(int format, const QByteArray& data, bool sensitive);

    bool m_Active;
    bool m_Focused;
    Uint32 m_FocusLostTicks;
    Uint32 m_NextPollTicks;

    // Change count of the local clipboard content that the host already knows
    bool m_HasSyncedChangeCount;
    quint64 m_SyncedChangeCount;

    // Last content that we placed on the local clipboard for the host
    int m_AppliedHostFormat;
    QByteArray m_AppliedHostData;
    Uint32 m_AppliedHostTicks;

    // Content from the host that is waiting to be placed on the local clipboard
    QMutex m_PendingHostLock;
    int m_PendingHostFormat;
    QByteArray m_PendingHostData;
    bool m_PendingHostSensitive;
    bool m_HasPendingHostContent;
};
