#pragma once

#include <QByteArray>
#include <QMutex>

#include "SDL_compat.h"

// Shares the text on the local clipboard with the host and vice versa.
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

    // This function may be called on any thread
    void queueHostText(const QByteArray& text, bool sensitive);

private:
    void applyHostText();
    void sendLocalText();

    bool isRecentHostText(const QByteArray& text);

    // Platform-specific clipboard access
    static quint64 getChangeCount();
    static bool readText(QByteArray& text, bool& sensitive);
    static bool writeText(const QByteArray& text, bool sensitive);

    bool m_Active;
    bool m_Focused;
    Uint32 m_FocusLostTicks;
    Uint32 m_NextPollTicks;

    // Change count of the local clipboard content that the host already knows
    bool m_HasSyncedChangeCount;
    quint64 m_SyncedChangeCount;

    // Last text that we placed on the local clipboard for the host
    QByteArray m_AppliedHostText;
    Uint32 m_AppliedHostTextTicks;

    // Text from the host that is waiting to be placed on the local clipboard
    QMutex m_PendingHostTextLock;
    QByteArray m_PendingHostText;
    bool m_PendingHostTextSensitive;
    bool m_HasPendingHostText;
};
