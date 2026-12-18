#pragma once

#include <QByteArray>
#include <QMutex>
#include <QStringList>

#include "SDL_compat.h"
#include "video/overlaymanager.h"

// Shares text, images and files on the local clipboard with the host and vice versa.
//
// Local content is sent to the host when the stream window has focus. Content
// from the host is placed on the local clipboard as soon as it arrives. The host
// holds large content back until the stream window loses focus.
//
// Dictation tools and clipboard managers insert their text by placing it on the
// clipboard and pressing the paste shortcut for the user. The stream window can't
// paste, so the content is passed on to the host, which pastes it there instead.
class ClipboardSync
{
public:
    ClipboardSync();

    // These functions must be called on the main thread
    void start(Overlay::OverlayManager* overlayManager);
    void stop();
    void notifyFocusGained();
    void notifyFocusLost();
    void update();
    void poll();

    // Returns true if the key event belongs to a paste by another
    // application and must not be sent to the host.
    bool handleKeyEvent(SDL_KeyboardEvent* event);

    // This function may be called on any thread. The format is one
    // of the LI_CLIPBOARD_FORMAT_* values.
    void queueHostContent(int format, const QByteArray& data, bool sensitive);

private:
    void applyHostContent();
    bool sendLocalContent(bool paste = false);
    void updateTransferNotice();

    static int SDLCALL eventWatch(void* userdata, SDL_Event* event);

    bool isRecentHostContent(int format, const QByteArray& data);

    // Files from the host are stored here until other content replaces them
    static QString getFilesDirectory();
    static void removeFilesDirectory();

    // Platform-specific clipboard access. Text is UTF-8 encoded and images
    // are PNG encoded. Text is preferred if the clipboard has both.
    static quint64 getChangeCount();
    static bool readContent(int& format, QByteArray& data, bool& sensitive);
    static bool writeContent(int format, const QByteArray& data, bool sensitive);

    // These return false if the clipboard has no files or can't hold them
    static bool readFiles(QStringList& paths);
    static bool writeFiles(const QStringList& paths);

    // Returns true if the key event that SDL is processing right now is the
    // paste shortcut pressed by another application instead of the user.
    static bool isPasteKeyEvent();

    bool m_Active;
    bool m_Focused;
    Uint32 m_NextPollTicks;

    // Key press of a paste by another application that we have not handled yet,
    // and whether we are waiting for the release of that key.
    bool m_HasPasteKey;
    Uint32 m_PasteKeyTimestamp;
    bool m_PasteKeyDown;

    // Tells the user about transfers that take a moment
    Overlay::OverlayManager* m_OverlayManager;
    bool m_TransferWasActive;
    bool m_TransferNoticeShown;

    // Change count of the local clipboard content that the host already knows
    bool m_HasSyncedChangeCount;
    quint64 m_SyncedChangeCount;

    // Content that the host got from us and still has on its clipboard as far as we know
    bool m_HostHasSentContent;
    int m_SentFormat;
    qsizetype m_SentSize;
    size_t m_SentHash;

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
    bool m_HostClipboardChanged;
};
