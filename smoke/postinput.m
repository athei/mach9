/* The host program bundle-wine.sh builds to give a Wine program input as a user
 * does, with posted events, for smoke/sizing.c, smoke/capturekeys.c and
 * smoke/rawmotion.c, or only activates it, for smoke/ownedcover.c:
 *
 *   postinput <command>...
 *   postinput --activate <command>...
 *
 * It runs the command with its standard output on a pipe and copies each line
 * to its own. Some lines ask for input to the on-screen window of layer 0 of
 * the command's process, which it activates first, each kind once:
 *
 * - " ready" at the end: it drags one of the window's edges 100 points out in
 *   about a second. It drags only where a click reaches the window, so that it
 *   never moves another program's window: it tries several points of the right,
 *   left and bottom edges, and starts no more tries after eight seconds, in
 *   which the program may move its window to other places. It prints
 *   "postinput: dragged".
 * - " waits for motion": it moves the pointer over the window, MOVES times by
 *   2,1 points, clicks AWAY points to the right of that without a move, turns
 *   the wheel by one notch another AWAY points further, and prints
 *   "postinput: moved". If GameController reports no mouse, Wine takes raw
 *   motion from the position of every event. The click and the notch then stay
 *   where the motion ended, and it says so.
 * - " waits for the keys": it presses Ctrl+Shift+P once, and prints
 *   "postinput: pressed".
 *
 * The pointer then goes back to where it was. For each other window that was in
 * the way it prints "postinput: covered by <owner>, pid <n>, window <n>,
 * layer <n>, <bounds>", and "postinput: failed: <why>" when it gave no input. It
 * exits with the command's exit status.
 *
 * Posting events needs the Accessibility permission of the app that runs the
 * bundle step. Without it, it prints "postinput: no access to post events" and
 * exits with 0 without running the command.
 *
 * With --activate it posts nothing and needs no permission. At a line with
 * " waits for the activation" at the end it makes the program the active
 * application, which macOS does not do for every program that asks for it
 * itself, and prints "postinput: activated". */

#import <Cocoa/Cocoa.h>
#import <GameController/GameController.h>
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
#define MOVES 100
#define MOVE_PAUSE 8000
#define AWAY 20
#define KEY_PAUSE 150000
/* how long P stays down: many frames of the program, also on a loaded machine */
#define KEY_HOLD 500000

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
        printf("postinput: covered by window %u, which is not in the list\n", number);
        return;
    }
    CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)window[(id)kCGWindowBounds], &bounds);
    printf("postinput: covered by %s, pid %d, window %u, layer %d, %.0fx%.0f at %.0f,%.0f\n",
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
                printf("postinput: dragged, the window is gone\n");
                return;
            }
            if (!CGSizeEqualToSize(after.bounds.size, target.bounds.size))
            {
                printf("postinput: dragged\n");
                return;
            }
            failure = "the window kept its size";
            break;
        }
    }
    printf("postinput: failed: %s\n", failure);
}

/* Bring the program to the front, until end. */
static BOOL activate(pid_t pid, NSTimeInterval end)
{
    NSRunningApplication *program = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];

    while (!program.active && NSProcessInfo.processInfo.systemUptime < end)
    {
        [program activateWithOptions:0];
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    }
    return program.active;
}

/* Whether GameController reports a mouse, for which it may need a moment. */
static BOOL has_gcmouse(void)
{
    int i;

    for (i = 0; i < 10 && !GCMouse.mice.count; i++)
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    return GCMouse.mice.count != 0;
}

/* Move the pointer over the window, click and turn the wheel. */
static void move_in_window(pid_t pid)
{
    static const double rows[] = {0.5, 0.35, 0.65};
    const char *failure = "no window of the program";
    struct target target;
    NSTimeInterval end;
    unsigned int row;
    int i, away = has_gcmouse() ? AWAY : 0;

    if (!away) printf("postinput: GameController reports no mouse, so the click and the notch stay in place\n");
    for (end = NSProcessInfo.processInfo.systemUptime + TRY_TIME; NSProcessInfo.processInfo.systemUptime < end;
         usleep(TRY_PAUSE))
    {
        if (!activate(pid, end))
        {
            failure = "the program did not become active";
            break;
        }
        if (!find_window(pid, &target)) continue;
        failure = "other windows cover the window";
        for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++)
        {
            CGPoint from = CGPointMake(round(target.bounds.origin.x + 0.2 * target.bounds.size.width),
                                       round(target.bounds.origin.y + rows[row] * target.bounds.size.height));
            CGPoint to = CGPointMake(from.x + 2 * MOVES, from.y + MOVES), before;
            CGPoint click = CGPointMake(to.x + away, to.y), notch = CGPointMake(click.x + away, to.y);
            CGEventRef event;

            if (window_at(from) != target.window || window_at(notch) != target.window)
            {
                print_covering(window_at(from) != target.window ? window_at(from) : window_at(notch));
                continue;
            }
            event = CGEventCreate(NULL);
            before = CGEventGetLocation(event);
            CFRelease(event);
            CGWarpMouseCursorPosition(from);
            CGAssociateMouseAndMouseCursorPosition(true);
            usleep(300000);
            if (still_there(pid, &target, from) && still_there(pid, &target, notch))
            {
                post(kCGEventMouseMoved, from, 0, 0);
                for (i = 1; i <= MOVES; i++)
                {
                    usleep(MOVE_PAUSE);
                    post(kCGEventMouseMoved, CGPointMake(from.x + 2 * i, from.y + i), 2, 1);
                }
                usleep(TRY_PAUSE);
                post(kCGEventLeftMouseDown, click, 0, 0);
                usleep(TRY_PAUSE);
                post(kCGEventLeftMouseUp, click, 0, 0);
                usleep(TRY_PAUSE);
                /* a warp gives no event, and the wheel's has the pointer's position */
                CGWarpMouseCursorPosition(notch);
                CGAssociateMouseAndMouseCursorPosition(true);
                usleep(TRY_PAUSE);
                event = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 1, 1);
                CGEventPost(kCGHIDEventTap, event);
                CFRelease(event);
                usleep(TRY_PAUSE);
                failure = NULL;
            }
            else failure = "the window moved or was covered before the motion";
            CGWarpMouseCursorPosition(before);
            CGAssociateMouseAndMouseCursorPosition(true);
            if (!failure)
            {
                printf("postinput: moved\n");
                return;
            }
            break;
        }
    }
    printf("postinput: failed: %s\n", failure);
}

/* Press Ctrl+Shift+P, unless another program would get it. */
static void press_keys(pid_t pid)
{
    static const struct { CGKeyCode code; CGEventFlags flags; } keys[] =
    {
        {59 /* kVK_Control */, kCGEventFlagMaskControl},
        {56 /* kVK_Shift */, kCGEventFlagMaskControl | kCGEventFlagMaskShift},
        {35 /* kVK_ANSI_P */, kCGEventFlagMaskControl | kCGEventFlagMaskShift},
    };
    CGEventRef event;
    int i;

    if (!activate(pid, NSProcessInfo.processInfo.systemUptime + TRY_TIME))
    {
        printf("postinput: failed: the program did not become active\n");
        return;
    }
    usleep(KEY_PAUSE);
    for (i = 0; i < 3; i++)
    {
        event = CGEventCreateKeyboardEvent(NULL, keys[i].code, true);
        CGEventSetFlags(event, keys[i].flags);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        usleep(i == 2 ? KEY_HOLD : KEY_PAUSE);
    }
    for (i = 2; i >= 0; i--)
    {
        event = CGEventCreateKeyboardEvent(NULL, keys[i].code, false);
        CGEventSetFlags(event, i ? keys[i - 1].flags : 0);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        usleep(KEY_PAUSE / 5);
    }
    printf("postinput: pressed\n");
}

/* Make the program the active application. */
static void only_activate(pid_t pid)
{
    if (activate(pid, NSProcessInfo.processInfo.systemUptime + TRY_TIME)) printf("postinput: activated\n");
    else printf("postinput: failed: the program did not become active\n");
}

int main(int argc, char **argv)
{
    static const struct { const char *line; void (*give)(pid_t); } inputs[] =
    {
        {" ready", resize_window}, {" waits for motion", move_in_window}, {" waits for the keys", press_keys},
        {" waits for the activation", only_activate},
    };
    posix_spawn_file_actions_t actions;
    unsigned int i, given = 0;
    int fds[2], status;
    char line[4096];
    FILE *out;
    pid_t pid;
    BOOL activate_only = argc > 1 && !strcmp(argv[1], "--activate");

    argv += activate_only;
    argc -= activate_only;
    if (argc < 2)
    {
        fprintf(stderr, "usage: postinput [--activate] <command>...\n");
        return 2;
    }
    if (!activate_only && !CGPreflightPostEventAccess())
    {
        printf("postinput: no access to post events\n");
        return 0;
    }
    [NSApplication sharedApplication];
    if (pipe(fds)) return 2;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    if (posix_spawnp(&pid, argv[1], &actions, NULL, argv + 1, environ))
    {
        perror("postinput: posix_spawnp");
        return 2;
    }
    close(fds[1]);
    out = fdopen(fds[0], "r");
    while (fgets(line, sizeof(line), out))
    {
        fputs(line, stdout);
        fflush(stdout);
        line[strcspn(line, "\r\n")] = 0;
        for (i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++)
        {
            size_t length = strlen(inputs[i].line);

            if (activate_only != (inputs[i].give == only_activate)) continue;
            if (given & (1 << i) || strlen(line) < length || strcmp(line + strlen(line) - length, inputs[i].line))
                continue;
            given |= 1 << i;
            @autoreleasepool { inputs[i].give(pid); }
            fflush(stdout);
        }
    }
    if (waitpid(pid, &status, 0) != pid) return 2;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
