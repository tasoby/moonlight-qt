#include "clipboardsync.h"

#include <Limelight.h>

#include <QString>

#import <AppKit/AppKit.h>

// Password managers add this type to mark confidential content, so clipboard
// managers can leave it out of their history (see nspasteboard.org).
static NSString* const k_ConcealedType = @"org.nspasteboard.ConcealedType";

quint64 ClipboardSync::getChangeCount()
{
    return (quint64)[[NSPasteboard generalPasteboard] changeCount];
}

bool ClipboardSync::readContent(int& format, QByteArray& data, bool& sensitive)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];

        // Check the available types first to avoid reading the content needlessly.
        // This returns the first type of our list that is on the pasteboard.
        NSString* type = [pasteboard availableTypeFromArray:@[NSPasteboardTypeString, NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
        if (type == nil) {
            return false;
        }

        if ([type isEqualToString:NSPasteboardTypeString]) {
            NSString* string = [pasteboard stringForType:NSPasteboardTypeString];
            if (string == nil) {
                return false;
            }

            format = LI_CLIPBOARD_FORMAT_TEXT;
            data = QString::fromNSString(string).toUtf8();
        }
        else {
            NSData* imageData = [pasteboard dataForType:type];
            if (imageData == nil) {
                return false;
            }

            if ([type isEqualToString:NSPasteboardTypeTIFF]) {
                // Images are shared as PNG
                NSBitmapImageRep* imageRep = [NSBitmapImageRep imageRepWithData:imageData];
                imageData = [imageRep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
                if (imageData == nil) {
                    return false;
                }
            }

            format = LI_CLIPBOARD_FORMAT_PNG;
            data = QByteArray::fromNSData(imageData);
        }

        sensitive = [[pasteboard types] containsObject:k_ConcealedType];
        return true;
    }
}

bool ClipboardSync::readFiles(QStringList& paths)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];

        // Check the available types first to avoid reading the content needlessly
        if ([pasteboard availableTypeFromArray:@[NSPasteboardTypeFileURL]] == nil) {
            return false;
        }

        NSArray<NSURL*>* urls = [pasteboard readObjectsForClasses:@[[NSURL class]]
                                                          options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
        for (NSURL* url in urls) {
            paths.append(QString::fromNSString([url path]));
        }

        return !paths.isEmpty();
    }
}

bool ClipboardSync::writeFiles(const QStringList& paths)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        NSMutableArray<NSURL*>* urls = [NSMutableArray array];

        for (const QString& path : paths) {
            [urls addObject:[NSURL fileURLWithPath:path.toNSString()]];
        }

        [pasteboard clearContents];
        return [pasteboard writeObjects:urls];
    }
}

bool ClipboardSync::writeContent(int format, const QByteArray& data, bool sensitive)
{
    @autoreleasepool {
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        NSString* type = format == LI_CLIPBOARD_FORMAT_TEXT ? NSPasteboardTypeString : NSPasteboardTypePNG;

        if (sensitive) {
            [pasteboard declareTypes:@[type, k_ConcealedType] owner:nil];
            [pasteboard setData:[NSData data] forType:k_ConcealedType];
        }
        else {
            [pasteboard declareTypes:@[type] owner:nil];
        }

        if (format == LI_CLIPBOARD_FORMAT_TEXT) {
            return [pasteboard setString:QString::fromUtf8(data).toNSString() forType:type];
        }
        else {
            return [pasteboard setData:data.toNSData() forType:type];
        }
    }
}
