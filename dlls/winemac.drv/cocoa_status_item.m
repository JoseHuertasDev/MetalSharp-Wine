/*
 * MACDRV Cocoa status item class
 *
 * Copyright 2011, 2012, 2013 Ken Thomases for CodeWeavers Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#import "config.h"
#import "macdrv.h"
#import "macdrv_res.h"

#import <Cocoa/Cocoa.h>
#import "cocoa_app.h"
#import "cocoa_event.h"

#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"


@interface WineStatusItem : NSView
{
    NSStatusItem* item;
    WineEventQueue* queue;
    NSTrackingArea* trackingArea;
    NSImage* image;
    NSTimeInterval lastRestoreTime;
}

@property (retain, nonatomic) NSStatusItem* item;
@property (assign, nonatomic) WineEventQueue* queue;
@property (retain, nonatomic) NSImage* image;

@end


@implementation WineStatusItem

@synthesize item, queue, image;

    - (id) initWithEventQueue:(WineEventQueue*)inQueue ownerPID:(int)pid
    {
        NSStatusBar* statusBar = [NSStatusBar systemStatusBar];
        CGFloat thickness = [statusBar thickness];

        self = [super initWithFrame:NSMakeRect(0, 0, thickness, thickness)];
        if (self)
        {
            item = [[statusBar statusItemWithLength:NSSquareStatusItemLength] retain];
            // This is a retain cycle which is broken in -removeFromStatusBar.
            [item setView:self];

            if ([NSApp activationPolicy] == NSApplicationActivationPolicyProhibited)
                [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

            queue = inQueue;
            if (pid > 1)
                [[NSDistributedNotificationCenter defaultCenter]
                    addObserver:self selector:@selector(restoreLauncher:)
                    name:WineRestoreTrayWindowNotification object:@(pid).stringValue
                    suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];

            trackingArea = [[NSTrackingArea alloc] initWithRect:[self bounds]
                                                        options:NSTrackingMouseMoved | NSTrackingActiveAlways | NSTrackingInVisibleRect
                                                          owner:self
                                                       userInfo:nil];
            [self addTrackingArea:trackingArea];
        }
        return self;
    }

    - (void) dealloc
    {
        if (item)
        {
            NSStatusBar* statusBar = [NSStatusBar systemStatusBar];
            [statusBar removeStatusItem:item];
            [item release];
        }
        [image release];
        [trackingArea release];
        [super dealloc];
    }

    - (void) setImage:(NSImage*)inImage
    {
        if (image != inImage)
        {
            [image release];
            image = [inImage retain];
            [self setNeedsDisplay:YES];
        }
    }

    - (void) removeFromStatusBar
    {
        if (item)
        {
            NSStatusBar* statusBar = [NSStatusBar systemStatusBar];
            [statusBar removeStatusItem:item];
            [[NSDistributedNotificationCenter defaultCenter] removeObserver:self];
            [item setView:nil];

            [queue discardEventsPassingTest:^BOOL (macdrv_event* event){
                return ((event->type == STATUS_ITEM_MOUSE_BUTTON && event->status_item_mouse_button.item == self) ||
                        (event->type == STATUS_ITEM_MOUSE_MOVE && event->status_item_mouse_move.item == self));
            }];

            self.item = nil;
        }
    }

    - (void) activateForStatusItemClick
    {
        if ([NSApp activationPolicy] == NSApplicationActivationPolicyProhibited)
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        if (![NSApp isActive])
        {
            if ([NSApp respondsToSelector:@selector(activate)])
                [NSApp activate];
            else
                [NSApp activateIgnoringOtherApps:YES];
        }
    }

    - (void) postButton:(NSInteger)button down:(BOOL)down count:(NSInteger)count point:(CGPoint)point restore:(BOOL)restore
    {
        macdrv_event* event = macdrv_create_event(STATUS_ITEM_MOUSE_BUTTON, nil);
        event->status_item_mouse_button.item = self;
        event->status_item_mouse_button.button = button;
        event->status_item_mouse_button.down = down;
        event->status_item_mouse_button.count = count;
        event->status_item_mouse_button.restore = restore;
        event->status_item_mouse_button.x = floor(point.x);
        event->status_item_mouse_button.y = floor(point.y);
        [queue postEvent:event];
        macdrv_release_event(event);
    }

    - (void) postMouseButtonEvent:(NSEvent*)nsevent
    {
        NSUInteger typeMask = NSEventMaskFromType([nsevent type]);
        CGPoint point = CGEventGetLocation([nsevent CGEvent]);
        BOOL down = (typeMask & (NSEventMaskLeftMouseDown |
                                 NSEventMaskRightMouseDown |
                                 NSEventMaskOtherMouseDown)) != 0;
        /* NSStatusItem can deliver a rightMouseDown/Up pair with buttonNumber
           zero. The event type still identifies the physical button. */
        NSInteger button = nsevent.buttonNumber;
        if (typeMask & (NSEventMaskRightMouseDown | NSEventMaskRightMouseUp)) button = 1;
        else if (typeMask & (NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp)) button = 0;

        /* A managed left click reopens the host instead. Activating Explorer
           too can give its first tooltip focus after the launcher is up. */
        if (down && button != 0) [self activateForStatusItemClick];
        [self postButton:button down:down count:nsevent.clickCount
                   point:cgpoint_win_from_mac_screen(point) restore:NO];
    }

    - (void) restoreLauncher:(id)sender
    {
        if (![NSThread isMainThread])
        {
            dispatch_async(dispatch_get_main_queue(), ^{ [self restoreLauncher:sender]; });
            return;
        }

        /* Dock activation and reopen can both arrive for a single click. */
        NSTimeInterval now = [NSProcessInfo processInfo].systemUptime;
        if (!item || now - lastRestoreTime < [NSEvent doubleClickInterval]) return;
        lastRestoreTime = now;
        CGPoint point = [NSEvent mouseLocation];
        point.y = NSMaxY([NSScreen screens].firstObject.frame) - point.y;
        point = cgpoint_win_from_mac_screen(point);
        [self postButton:0 down:YES count:1 point:point restore:YES];
        [self postButton:0 down:NO count:1 point:point restore:YES];
    }

    - (void) reopenHost:(NSRunningApplication*)host
    {
        if (!item || !host || host.terminated || !host.bundleURL) return;

        /* Reopen the existing Dock app through Launch Services. An accessory
           process cannot take the foreground from another app across Spaces. */
        NSWorkspaceOpenConfiguration *config = [NSWorkspaceOpenConfiguration configuration];
        config.createsNewApplicationInstance = NO;
        config.allowsRunningApplicationSubstitution = NO;
        config.addsToRecentItems = NO;
        config.promptsUserIfNeeded = NO;
        [[NSWorkspace sharedWorkspace] openApplicationAtURL:host.bundleURL configuration:config
            completionHandler:^(NSRunningApplication *app, NSError *error) {
                if (error && !host.terminated) [self restoreLauncher:nil];
            }];
    }

    - (void) showLauncher:(NSMenuItem*)sender
    {
        [self reopenHost:sender.representedObject];
    }

    - (void) quitLauncher:(NSMenuItem*)sender
    {
        NSRunningApplication *host = sender.representedObject;
        if (item && !host.terminated) [host terminate];
    }

    - (void) handleLauncherClick:(int)pid menu:(BOOL)showMenu
    {
        NSRunningApplication *host = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (!item || host.terminated || ![host.bundleIdentifier hasPrefix:@"io.blackwine.shortcut."]) return;
        if (!showMenu)
        {
            [self reopenHost:host];
            return;
        }

        /* This launcher treats both buttons as Show. Give its managed session
           a Quit command without replacing other programs' Windows menus. */
        NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
        NSString *name = host.localizedName;
        NSDictionary *strings = (NSDictionary *)localized_strings;
        NSMenuItem *show = [menu addItemWithTitle:strings[@(STRING_MENU_ITEM_BRING_ALL_TO_FRONT)] ?: name
                                         action:@selector(showLauncher:) keyEquivalent:@""];
        show.target = self;
        show.representedObject = host;
        [menu addItem:[NSMenuItem separatorItem]];
        NSString *title = [NSString stringWithFormat:strings[@(STRING_MENU_ITEM_QUIT_APPNAME)] ?: @"Quit %@", name];
        NSMenuItem *quit = [menu addItemWithTitle:title action:@selector(quitLauncher:) keyEquivalent:@""];
        quit.target = self;
        quit.representedObject = host;
        [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, 0) inView:self];
    }


    /*
     * ---------- NSView methods ----------
     */
    - (BOOL) acceptsFirstMouse:(NSEvent*)event
    {
        return YES;
    }

    - (void) drawRect:(NSRect)rect
    {
        [item drawStatusBarBackgroundInRect:[self bounds] withHighlight:NO];

        if (image)
        {
            NSSize imageSize = [image size];
            NSRect bounds = [self bounds];
            NSPoint imageOrigin = NSMakePoint(NSMidX(bounds) - imageSize.width / 2,
                                              NSMidY(bounds) - imageSize.height / 2);

            imageOrigin = [self convertPointToBase:imageOrigin];
            imageOrigin.x = floor(imageOrigin.x);
            imageOrigin.y = floor(imageOrigin.y);
            imageOrigin = [self convertPointFromBase:imageOrigin];

            [image drawAtPoint:imageOrigin
                      fromRect:NSZeroRect
                     operation:NSCompositingOperationSourceOver
                      fraction:1];
        }
    }


    /*
     * ---------- NSResponder methods ----------
     */
    - (void) mouseDown:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

    - (void) mouseDragged:(NSEvent*)event
    {
        [self mouseMoved:event];
    }

    - (void) mouseMoved:(NSEvent*)nsevent
    {
        macdrv_event* event;
        CGPoint point = CGEventGetLocation([nsevent CGEvent]);

        point = cgpoint_win_from_mac_screen(point);

        event = macdrv_create_event(STATUS_ITEM_MOUSE_MOVE, nil);
        event->status_item_mouse_move.item = self;
        event->status_item_mouse_move.x = floor(point.x);
        event->status_item_mouse_move.y = floor(point.y);
        [queue postEvent:event];
        macdrv_release_event(event);
    }

    - (void) mouseUp:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

    - (void) otherMouseDown:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

    - (void) otherMouseDragged:(NSEvent*)event
    {
        [self mouseMoved:event];
    }

    - (void) otherMouseUp:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

    - (void) rightMouseDown:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

    - (void) rightMouseDragged:(NSEvent*)event
    {
        [self mouseMoved:event];
    }

    - (void) rightMouseUp:(NSEvent*)event
    {
        [self postMouseButtonEvent:event];
    }

@end


/***********************************************************************
 *              macdrv_create_status_item
 *
 * Creates a new status item in the status bar.
 */
WineStatusItem *macdrv_create_status_item(WineEventQueue *queue, int owner_pid)
{
    __block WineStatusItem* statusItem;

    OnMainThread(^{
        statusItem = [[WineStatusItem alloc] initWithEventQueue:queue ownerPID:owner_pid];
    });

    return statusItem;
}

void macdrv_activate_status_item(WineStatusItem *item)
{
    OnMainThread(^{
        [item activateForStatusItemClick];
    });
}

void macdrv_handle_launcher_click(WineStatusItem *item, int host_pid, bool menu)
{
    OnMainThreadAsync(^{
        [item handleLauncherClick:host_pid menu:menu];
    });
}


/***********************************************************************
 *              macdrv_destroy_status_item
 *
 * Removes a status item previously returned by
 * macdrv_create_status_item() from the status bar and destroys it.
 */
void macdrv_destroy_status_item(WineStatusItem *statusItem)
{
    OnMainThreadAsync(^{
        [statusItem removeFromStatusBar];
        [statusItem release];
    });
}

/***********************************************************************
 *              macdrv_set_status_item_image
 *
 * Sets the image for a status item.  If cgimage is NULL, clears the
 * image of the status item (leaving it a blank spot on the menu bar).
 */
void macdrv_set_status_item_image(WineStatusItem *statusItem, CGImageRef cgimage)
{
    CGImageRetain(cgimage);

    OnMainThreadAsync(^{
        NSImage* image = nil;
        if (cgimage)
        {
            NSSize size;
            CGFloat maxSize = [[NSStatusBar systemStatusBar] thickness];
            BOOL changed = FALSE;

            image = [[NSImage alloc] initWithCGImage:cgimage size:NSZeroSize];
            CGImageRelease(cgimage);
            size = [image size];
            while (size.width > maxSize || size.height > maxSize)
            {
                size.width /= 2.0;
                size.height /= 2.0;
                changed = TRUE;
            }
            if (changed)
                [image setSize:size];
        }
        statusItem.image = image;
        [image release];
    });
}

/***********************************************************************
 *              macdrv_set_status_item_tooltip
 *
 * Sets the tooltip string for a status item.  If cftip is NULL, clears
 * the tooltip string for the status item.
 */
void macdrv_set_status_item_tooltip(WineStatusItem *statusItem, CFStringRef cftip)
{
    NSString* tip = (NSString*)cftip;

    if (![tip length]) tip = nil;
    OnMainThreadAsync(^{
        [statusItem setToolTip:tip];
    });
}
