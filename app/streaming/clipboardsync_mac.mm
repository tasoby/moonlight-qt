#include "clipboardsync.h"

#include <QString>

#import <AppKit/AppKit.h>

// Password managers add this type to mark confidential content, so clipboard
// managers can leave it out of their history (see nspasteboard.org).
static NSString* const k_ConcealedType = @"org.nspasteboard.ConcealedType";

quint64 ClipboardSync::getChangeCount()
{
    return (quint64)[[NSPasteboard generalPasteboard] changeCount];
}

bool ClipboardSync::readText(QByteArray& text, bool& sensitive)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];

        // Check the available types first to avoid reading the content needlessly
        if ([pasteboard availableTypeFromArray:@[NSPasteboardTypeString]] == nil) {
            return false;
        }

        NSString* string = [pasteboard stringForType:NSPasteboardTypeString];
        if (string == nil) {
            return false;
        }

        text = QString::fromNSString(string).toUtf8();
        sensitive = [[pasteboard types] containsObject:k_ConcealedType];
        return true;
    }
}

bool ClipboardSync::writeText(const QByteArray& text, bool sensitive)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        NSString* string = QString::fromUtf8(text).toNSString();

        if (sensitive) {
            [pasteboard declareTypes:@[NSPasteboardTypeString, k_ConcealedType] owner:nil];
            [pasteboard setData:[NSData data] forType:k_ConcealedType];
        }
        else {
            [pasteboard declareTypes:@[NSPasteboardTypeString] owner:nil];
        }

        return [pasteboard setString:string forType:NSPasteboardTypeString];
    }
}
