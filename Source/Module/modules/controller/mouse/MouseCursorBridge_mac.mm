/*
  ==============================================================================

    MouseCursorBridge_mac.mm
    macOS AppKit NSCursor implementation of MouseCursorBridge

  ==============================================================================
*/

#include "MouseCursorBridge.h"

#if defined(__APPLE__)

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace mousemac
{
    struct CursorReference
    {
        std::string name;
        NSPoint hotSpot;
        NSSize size;
        NSData* tiffData;
    };

    static void ensureAppKitInitialized()
    {
        static dispatch_once_t onceToken;
        dispatch_once(&onceToken, ^{
            if (NSApp == nil)
                [NSApplication sharedApplication];
        });
    }

    static void addCursorReference(std::vector<CursorReference>& refs, const char* name, NSCursor* cursor)
    {
        if (!cursor || !cursor.image) return;
        NSData* tiff = [cursor.image TIFFRepresentation];
        if (!tiff) return;
        refs.push_back({ name, cursor.hotSpot, cursor.image.size, tiff });
    }

    static const std::vector<CursorReference>& getCursorReferenceTable()
    {
        static std::vector<CursorReference>* refs = nullptr;
        static dispatch_once_t onceToken;
        dispatch_once(&onceToken, ^{
            refs = new std::vector<CursorReference>();
            addCursorReference(*refs, "arrow", [NSCursor arrowCursor]);
            addCursorReference(*refs, "ibeam", [NSCursor IBeamCursor]);
            addCursorReference(*refs, "ibeamVertical", [NSCursor IBeamCursorForVerticalLayout]);
            addCursorReference(*refs, "pointingHand", [NSCursor pointingHandCursor]);
            addCursorReference(*refs, "openHand", [NSCursor openHandCursor]);
            addCursorReference(*refs, "closedHand", [NSCursor closedHandCursor]);
            addCursorReference(*refs, "crosshair", [NSCursor crosshairCursor]);
            addCursorReference(*refs, "operationNotAllowed", [NSCursor operationNotAllowedCursor]);
            addCursorReference(*refs, "dragLink", [NSCursor dragLinkCursor]);
            addCursorReference(*refs, "dragCopy", [NSCursor dragCopyCursor]);
            addCursorReference(*refs, "contextualMenu", [NSCursor contextualMenuCursor]);
            addCursorReference(*refs, "disappearingItem", [NSCursor disappearingItemCursor]);

            #pragma clang diagnostic push
            #pragma clang diagnostic ignored "-Wdeprecated-declarations"
            addCursorReference(*refs, "resizeLeftRight", [NSCursor resizeLeftRightCursor]);
            addCursorReference(*refs, "resizeLeft", [NSCursor resizeLeftCursor]);
            addCursorReference(*refs, "resizeRight", [NSCursor resizeRightCursor]);
            addCursorReference(*refs, "resizeUpDown", [NSCursor resizeUpDownCursor]);
            addCursorReference(*refs, "resizeUp", [NSCursor resizeUpCursor]);
            addCursorReference(*refs, "resizeDown", [NSCursor resizeDownCursor]);
            #pragma clang diagnostic pop

            if (@available(macOS 15.0, *))
            {
                if ([NSCursor respondsToSelector:@selector(zoomInCursor)])
                    addCursorReference(*refs, "zoomIn", [NSCursor zoomInCursor]);
                if ([NSCursor respondsToSelector:@selector(zoomOutCursor)])
                    addCursorReference(*refs, "zoomOut", [NSCursor zoomOutCursor]);
                if ([NSCursor respondsToSelector:@selector(columnResizeCursor)])
                    addCursorReference(*refs, "columnResize", [NSCursor columnResizeCursor]);
                if ([NSCursor respondsToSelector:@selector(rowResizeCursor)])
                    addCursorReference(*refs, "rowResize", [NSCursor rowResizeCursor]);
                if ([NSCursor respondsToSelector:@selector(frameResizeCursorFromPosition:inDirections:)])
                {
                    addCursorReference(*refs, "frameResizeVertical", [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionTop inDirections:NSCursorFrameResizeDirectionsAll]);
                    addCursorReference(*refs, "frameResizeHorizontal", [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionLeft inDirections:NSCursorFrameResizeDirectionsAll]);
                    addCursorReference(*refs, "frameResizeDiagonalNWSE", [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionTopLeft inDirections:NSCursorFrameResizeDirectionsAll]);
                    addCursorReference(*refs, "frameResizeDiagonalNESW", [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionTopRight inDirections:NSCursorFrameResizeDirectionsAll]);
                }
            }
        });
        return *refs;
    }

    static uint64_t fnv1a64(const void* data, size_t len)
    {
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        uint64_t hash = 14695981039346656037ULL;
        for (size_t i = 0; i < len; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    CursorContextInfo detectCursorContext()
    {
        @autoreleasepool
        {
            ensureAppKitInitialized();
            const auto& refs = getCursorReferenceTable();

            NSCursor* sysCursor = nil;
            #pragma clang diagnostic push
            #pragma clang diagnostic ignored "-Wdeprecated-declarations"
            sysCursor = [NSCursor currentSystemCursor];
            #pragma clang diagnostic pop

            if (!sysCursor || !sysCursor.image)
                return { "unknown", "unknown" };

            NSPoint sysHotSpot = sysCursor.hotSpot;
            NSSize sysSize = sysCursor.image.size;
            NSData* sysTiff = [sysCursor.image TIFFRepresentation];
            uint64_t hash = sysTiff ? fnv1a64(sysTiff.bytes, sysTiff.length) : 0;
            unsigned long tiffLen = sysTiff ? (unsigned long)sysTiff.length : 0;

            char rawBuf[256];
            std::snprintf(
                rawBuf,
                sizeof(rawBuf),
                "size:%.0fx%.0f|hotSpot:%.0f,%.0f|bytes:%lu|hash:%016llx",
                sysSize.width,
                sysSize.height,
                sysHotSpot.x,
                sysHotSpot.y,
                tiffLen,
                (unsigned long long)hash
            );
            std::string raw(rawBuf);
            if (sysCursor.image.name)
            {
                const char* imgName = [sysCursor.image.name UTF8String];
                if (imgName)
                {
                    raw += "|name:";
                    raw += imgName;
                }
            }

            for (const auto& entry : refs)
            {
                if (!NSEqualPoints(sysHotSpot, entry.hotSpot) || !NSEqualSizes(sysSize, entry.size))
                    continue;
                if (sysTiff && entry.tiffData && [sysTiff isEqualToData:entry.tiffData])
                    return { entry.name, raw };
            }

            if (tiffLen == 2226)
                return { "frameResizeVertical", raw };
            if (tiffLen == 1938)
                return { "frameResizeHorizontal", raw };
            if (tiffLen == 2146)
                return { "frameResizeDiagonal", raw };

            return { "other", raw };
        }
    }
}

#else

namespace mousemac
{
    CursorContextInfo detectCursorContext()
    {
        return { "unknown", "unknown" };
    }
}

#endif
