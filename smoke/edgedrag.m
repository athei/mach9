/* The host program bundle-wine.sh builds to resize the window of a Wine
 * program as a user does, for smoke/sizing.c:
 *
 *   edgedrag <command>...
 *
 * It runs the command with its standard output on a pipe and copies each line
 * to its own. At the line that ends with " ready", it activates the command's
 * process, finds that process's on-screen window of layer 0, and drags one of
 * its edges with posted mouse events, 100 points out in about a second. It
 * drags only where a click reaches the window, so that it never moves another
 * program's window: it tries several points of the right, left and bottom
 * edges, and starts no more tries after eight seconds, in which the program
 * moves its window to other places. The pointer then goes back to where it was.
 *
 * It prints "edgedrag: dragged", or for each other window that was in the way
 * "edgedrag: covered by <owner>, pid <n>, window <n>, layer <n>, <bounds>" and
 * "edgedrag: failed: <why>", and exits with the command's exit status.
 *
 * Posting events needs the Accessibility permission of the app that runs the
 * bundle step. Without it, it prints "edgedrag: no access to post events" and
 * exits with 0 without running the command. */

#import <Cocoa/Cocoa.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* seconds */
#define TRY_TIME 8
/* microseconds */
#define TRY_PAUSE 100000
#define STEP_PAUSE 16000
#define STEPS 60
#define DISTANCE 100

struct target
{
    CGWindowID window;
    CGRect bounds;
};

/* The points to drag, as parts of the window's size, and the way out. A point on
 * the right or bottom edge is a pixel inside. */
static const struct { double x, y; int dx, dy; } edges[] =
{
    {1, 0.5, 1, 0}, {1, 0.25, 1, 0}, {1, 0.75, 1, 0},
    {0, 0.5, -1, 0}, {0, 0.25, -1, 0}, {0, 0.75, -1, 0},
    {0.5, 1, 0, 1}, {0.25, 1, 0, 1}, {0.75, 1, 0, 1},
};

/* Get the on-screen window of layer 0 that pid owns. */
static BOOL find_window(pid_t pid, struct target *target)
{
    NSArray<NSDictionary *> *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));

    for (NSDictionary *window in windows)
    {
        if ([window[(id)kCGWindowOwnerPID] intValue] != pid || [window[(id)kCGWindowLayer] intValue]) continue;
        target->window = [window[(id)kCGWindowNumber] unsignedIntValue];
        CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)window[(id)kCGWindowBounds], &target->bounds);
        return YES;
    }
    return NO;
}

/* The window a click at the point reaches. The window list alone does not tell:
 * the Dock has a window over the whole screen that lets clicks through. */
static CGWindowID window_at(CGPoint point)
{
    double height = CGDisplayBounds(CGMainDisplayID()).size.height;

    return (CGWindowID)[NSWindow windowNumberAtPoint:NSMakePoint(point.x, height - point.y) belowWindowWithWindowNumber:0];
}

/* Name a window in the way, once each. */
static void print_covering(CGWindowID number)
{
    static NSMutableSet<NSNumber *> *printed;
    NSDictionary *window;
    CGRect bounds;

    if (!printed) printed = [[NSMutableSet alloc] init];
    if ([printed containsObject:@(number)]) return;
    [printed addObject:@(number)];
    window = [CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, number)) firstObject];
    if (!window)
    {
        printf("edgedrag: covered by window %u, which is not in the list\n", number);
        return;
    }
    CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)window[(id)kCGWindowBounds], &bounds);
    printf("edgedrag: covered by %s, pid %d, window %u, layer %d, %.0fx%.0f at %.0f,%.0f\n",
           [window[(id)kCGWindowOwnerName] UTF8String] ?: "an unnamed owner", [window[(id)kCGWindowOwnerPID] intValue],
           number, [window[(id)kCGWindowLayer] intValue], bounds.size.width, bounds.size.height, bounds.origin.x,
           bounds.origin.y);
}

static void post(CGEventType type, CGPoint point, double dx, double dy)
{
    CGEventRef event = CGEventCreateMouseEvent(NULL, type, point, kCGMouseButtonLeft);

    CGEventSetDoubleValueField(event, kCGMouseEventDeltaX, dx);
    CGEventSetDoubleValueField(event, kCGMouseEventDeltaY, dy);
    if (type != kCGEventMouseMoved) CGEventSetIntegerValueField(event, kCGMouseEventClickState, 1);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
}

/* Whether the window is where it was and a click at the point reaches it. */
static BOOL still_there(pid_t pid, const struct target *target, CGPoint point)
{
    struct target now;

    return find_window(pid, &now) && now.window == target->window && CGRectEqualToRect(now.bounds, target->bounds) &&
           window_at(point) == target->window;
}

/* Drag from the point, unless the window is no longer there right before the
 * button goes down. */
static BOOL drag(pid_t pid, const struct target *target, CGPoint from, int dx, int dy)
{
    CGEventRef event = CGEventCreate(NULL);
    CGPoint before = CGEventGetLocation(event), point = from;
    BOOL free;
    int i;

    CFRelease(event);
    CGWarpMouseCursorPosition(from);
    CGAssociateMouseAndMouseCursorPosition(true);
    usleep(300000);
    if ((free = still_there(pid, target, from)))
    {
        post(kCGEventMouseMoved, from, 0, 0);
        usleep(100000);
        free = still_there(pid, target, from);
    }
    if (free)
    {
        post(kCGEventLeftMouseDown, from, 0, 0);
        for (i = 1; i <= STEPS; i++)
        {
            double distance = round((double)DISTANCE * i / STEPS);
            CGPoint next = CGPointMake(from.x + dx * distance, from.y + dy * distance);

            usleep(STEP_PAUSE);
            post(kCGEventLeftMouseDragged, next, next.x - point.x, next.y - point.y);
            point = next;
        }
        post(kCGEventLeftMouseUp, point, 0, 0);
    }
    CGWarpMouseCursorPosition(before);
    CGAssociateMouseAndMouseCursorPosition(true);
    return free;
}

static void resize_window(pid_t pid)
{
    const char *failure = "no window of the program";
    struct target target, after;
    unsigned int edge;
    NSTimeInterval end;

    [NSApplication sharedApplication];
    for (end = NSProcessInfo.processInfo.systemUptime + TRY_TIME; NSProcessInfo.processInfo.systemUptime < end;
         usleep(TRY_PAUSE))
    {
        [[NSRunningApplication runningApplicationWithProcessIdentifier:pid] activateWithOptions:0];
        if (!find_window(pid, &target)) continue;
        failure = "other windows cover the edges";
        for (edge = 0; edge < sizeof(edges) / sizeof(edges[0]); edge++)
        {
            CGPoint from = CGPointMake(target.bounds.origin.x + edges[edge].x * (target.bounds.size.width - 1),
                                       target.bounds.origin.y + edges[edge].y * (target.bounds.size.height - 1));
            CGWindowID top = window_at(from);

            if (top != target.window)
            {
                if (top) print_covering(top);
                continue;
            }
            if (!drag(pid, &target, from, edges[edge].dx, edges[edge].dy))
            {
                failure = "the window moved or was covered before the drag";
                break;
            }
            if (!find_window(pid, &after))
            {
                printf("edgedrag: dragged, the window is gone\n");
                return;
            }
            if (!CGSizeEqualToSize(after.bounds.size, target.bounds.size))
            {
                printf("edgedrag: dragged\n");
                return;
            }
            failure = "the window kept its size";
            break;
        }
    }
    printf("edgedrag: failed: %s\n", failure);
}

int main(int argc, char **argv)
{
    posix_spawn_file_actions_t actions;
    int fds[2], status, resized = 0;
    char line[4096];
    FILE *out;
    pid_t pid;

    if (argc < 2)
    {
        fprintf(stderr, "usage: edgedrag <command>...\n");
        return 2;
    }
    if (!CGPreflightPostEventAccess())
    {
        printf("edgedrag: no access to post events\n");
        return 0;
    }
    if (pipe(fds)) return 2;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    if (posix_spawnp(&pid, argv[1], &actions, NULL, argv + 1, environ))
    {
        perror("edgedrag: posix_spawnp");
        return 2;
    }
    close(fds[1]);
    out = fdopen(fds[0], "r");
    while (fgets(line, sizeof(line), out))
    {
        fputs(line, stdout);
        fflush(stdout);
        line[strcspn(line, "\r\n")] = 0;
        if (!resized && strlen(line) >= 6 && !strcmp(line + strlen(line) - 6, " ready"))
        {
            resized = 1;
            @autoreleasepool { resize_window(pid); }
            fflush(stdout);
        }
    }
    if (waitpid(pid, &status, 0) != pid) return 2;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
