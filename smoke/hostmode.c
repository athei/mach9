/* The host program bundle-wine.sh builds to change the Mac's display mode
 * while Wine runs. It switches the main display to another mode, waits, and
 * puts the original mode back.
 *
 *   hostmode                    another mode usable for the desktop whose
 *                               size in points differs from the current
 *                               mode's, at its refresh rate and pixels per
 *                               point when the display lists one, and of the
 *                               closest width among those
 *   hostmode <w>x<h>[@<hz>]     the mode of that size in points, and of that
 *                               refresh rate truncated to whole hertz, as
 *                               winemac.drv lists it
 *   hostmode --rate             a mode of the current size in points whose
 *                               refresh rate differs in whole hertz, at the
 *                               current pixels per point when the display
 *                               lists one, and of the closest rate among those
 *   hostmode --restore          only put the display back to its permanent
 *                               configuration (CGRestorePermanentDisplay-
 *                               Configuration) and print its mode
 *
 * It prints "hostmode: original <mode>" and "hostmode: set <mode>" once the
 * display reports the new mode, then waits for a line or the end of its
 * standard input, or for SIGINT, SIGTERM or SIGHUP. It then sets the
 * original mode again, prints "hostmode: restored <mode>" once the display
 * reports it, and exits with 0. A mode is "<w>x<h> points, <pw>x<ph>
 * pixels, <hz> Hz". Keep its standard input open while the mode is to stay:
 * a caller that dies closes it, and the end of input restores the mode.
 *
 * Without another mode on the main display, or another one of the size or
 * rate asked for, it prints "hostmode: no other mode" and exits with 0 without
 * changing anything. When CoreGraphics refuses the change, or the display
 * then reports another mode, it prints "hostmode: not set: <why>", sets the
 * original mode again unless the display still reports it, prints
 * "hostmode: restored <mode>" and exits with 3 without waiting. A failed
 * restore prints "hostmode: not restored: <why>" and exits with 1, bad
 * arguments with 2.
 *
 * The mode is set in a configuration completed with kCGConfigureForAppOnly,
 * which CoreGraphics reverts when the program terminates, and the user's
 * permanent configuration is never written. That revert also covers a
 * SIGKILL, which the program cannot handle: on macOS 27 the display was back
 * in the original mode two seconds after one. */

#include <ApplicationServices/ApplicationServices.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int signal_pipe[2];

static void on_signal(int sig)
{
    int saved = errno;
    char c = (char)sig;

    (void)!write(signal_pipe[1], &c, 1);
    errno = saved;
}

static void print_mode(const char *what, CGDisplayModeRef mode)
{
    printf("hostmode: %s %zux%zu points, %zux%zu pixels, %g Hz\n", what, CGDisplayModeGetWidth(mode),
           CGDisplayModeGetHeight(mode), CGDisplayModeGetPixelWidth(mode), CGDisplayModeGetPixelHeight(mode),
           CGDisplayModeGetRefreshRate(mode));
    fflush(stdout);
}

static int same_scale(CGDisplayModeRef a, CGDisplayModeRef b)
{
    return CGDisplayModeGetPixelWidth(a) * 1000 / CGDisplayModeGetWidth(a) ==
           CGDisplayModeGetPixelWidth(b) * 1000 / CGDisplayModeGetWidth(b);
}

/* <w>x<h> or <w>x<h>@<hz> */
static int parse_mode(const char *arg, size_t *width, size_t *height, long *hz)
{
    char rest[2];

    if (sscanf(arg, "%zux%zu%1s", width, height, rest) == 2) return *width && *height;
    return sscanf(arg, "%zux%zu@%ld%1s", width, height, hz, rest) == 3 && *width && *height && *hz >= 0;
}

static int same_rate(CGDisplayModeRef a, CGDisplayModeRef b)
{
    return (unsigned int)CGDisplayModeGetRefreshRate(a) == (unsigned int)CGDisplayModeGetRefreshRate(b);
}

/* The HiDPI duplicates all have the IO mode id 0, so compare what a mode is. */
static int same_mode(CGDisplayModeRef a, CGDisplayModeRef b)
{
    return CGDisplayModeGetWidth(a) == CGDisplayModeGetWidth(b) &&
           CGDisplayModeGetHeight(a) == CGDisplayModeGetHeight(b) &&
           CGDisplayModeGetPixelWidth(a) == CGDisplayModeGetPixelWidth(b) &&
           CGDisplayModeGetPixelHeight(a) == CGDisplayModeGetPixelHeight(b) &&
           CGDisplayModeGetRefreshRate(a) == CGDisplayModeGetRefreshRate(b);
}

/* hz for pick_mode: another rate than the original's */
#define OTHER_RATE -2

/* The mode to set, retained, or NULL. With width 0, a mode of another size,
 * preferring the original's rate and scale, then the width closest to the
 * original's; otherwise one of that size (and rate unless hz is -1) other than
 * the original, preferring the original's scale. With hz OTHER_RATE, the rate
 * differs from the original's in whole hertz, and the closest one wins among
 * those of the same rank. */
static CGDisplayModeRef pick_mode(CGDirectDisplayID display, CGDisplayModeRef original, size_t width,
                                  size_t height, long hz)
{
    /* the HiDPI modes of each size too, which macOS's scaled modes are */
    const void *key = kCGDisplayShowDuplicateLowResolutionModes, *value = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(display, options);
    size_t orig_width = CGDisplayModeGetWidth(original), best_distance = 0, distance;
    CGDisplayModeRef best = NULL;
    int best_rank = -1;
    CFIndex i;

    if (options) CFRelease(options);
    if (!modes) return NULL;
    for (i = 0; i < CFArrayGetCount(modes); i++)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        int rank;

        if (!CGDisplayModeIsUsableForDesktopGUI(mode) || same_mode(mode, original)) continue;
        if (!width)
        {
            if (CGDisplayModeGetWidth(mode) == orig_width &&
                CGDisplayModeGetHeight(mode) == CGDisplayModeGetHeight(original))
                continue;
            rank = same_rate(mode, original) * 2 + same_scale(mode, original);
        }
        else
        {
            if (CGDisplayModeGetWidth(mode) != width || CGDisplayModeGetHeight(mode) != height) continue;
            if (hz == OTHER_RATE && same_rate(mode, original)) continue;
            if (hz >= 0 && (long)CGDisplayModeGetRefreshRate(mode) != hz) continue;
            rank = same_scale(mode, original);
        }
        if (hz == OTHER_RATE)
            distance = fabs(CGDisplayModeGetRefreshRate(mode) - CGDisplayModeGetRefreshRate(original)) * 1000;
        else
            distance = CGDisplayModeGetWidth(mode) > orig_width ? CGDisplayModeGetWidth(mode) - orig_width
                                                                : orig_width - CGDisplayModeGetWidth(mode);
        if (rank > best_rank || (rank == best_rank && distance < best_distance))
        {
            best = mode;
            best_rank = rank;
            best_distance = distance;
        }
    }
    if (best) CGDisplayModeRetain(best);
    CFRelease(modes);
    return best;
}

/* 1 when the display reports mode, printing "hostmode: <what> <mode>", else 0,
 * printing "hostmode: <failed>: " and the mode it reports unless failed is
 * NULL. */
static int reports_mode(CGDirectDisplayID display, CGDisplayModeRef mode, const char *what, const char *failed)
{
    CGDisplayModeRef now;
    char prefix[64];
    int ok;

    if (!(now = CGDisplayCopyDisplayMode(display)))
    {
        if (failed) printf("hostmode: %s: CGDisplayCopyDisplayMode failed\n", failed);
        return 0;
    }
    if ((ok = same_mode(now, mode)))
        print_mode(what, now);
    else if (failed)
    {
        snprintf(prefix, sizeof(prefix), "%s: display reports", failed);
        print_mode(prefix, now);
    }
    CGDisplayModeRelease(now);
    return ok;
}

/* Set mode on display for as long as this program runs; 0 when the display
 * then reports it, printing "hostmode: <what> <mode>", else 1, printing why
 * after "hostmode: <failed>: ". */
static int set_mode(CGDirectDisplayID display, CGDisplayModeRef mode, const char *what, const char *failed)
{
    CGDisplayConfigRef config;
    CGError err;

    if ((err = CGBeginDisplayConfiguration(&config)))
    {
        printf("hostmode: %s: CGBeginDisplayConfiguration failed (%d)\n", failed, err);
        return 1;
    }
    if ((err = CGConfigureDisplayWithDisplayMode(config, display, mode, NULL)))
    {
        printf("hostmode: %s: CGConfigureDisplayWithDisplayMode failed (%d)\n", failed, err);
        CGCancelDisplayConfiguration(config);
        return 1;
    }
    if ((err = CGCompleteDisplayConfiguration(config, kCGConfigureForAppOnly)))
    {
        printf("hostmode: %s: CGCompleteDisplayConfiguration failed (%d)\n", failed, err);
        return 1;
    }
    return !reports_mode(display, mode, what, failed);
}

/* Read standard input until a line or its end, then wake wait_for_end. The
 * read blocks: poll() does not report the end of a FIFO's input on macOS. */
static void *read_input(void *arg)
{
    char buf[256];
    ssize_t n;

    (void)arg;
    while ((n = read(STDIN_FILENO, buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR))
        if (n > 0 && memchr(buf, '\n', n)) break;
    on_signal(0);
    return NULL;
}

/* Wait for a line or the end of standard input, or a signal. */
static void wait_for_end(void)
{
    struct pollfd fd = {.events = POLLIN};
    pthread_t reader;

    if (pipe(signal_pipe))
    {
        perror("hostmode: pipe");
        return;
    }
    fd.fd = signal_pipe[0];
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    if (pthread_create(&reader, NULL, read_input, NULL))
    {
        perror("hostmode: pthread_create");
        return;
    }
    while (poll(&fd, 1, -1) < 0)
    {
        if (errno == EINTR) continue;
        perror("hostmode: poll");
        return;
    }
}

int main(int argc, char **argv)
{
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayModeRef original, mode;
    size_t width = 0, height = 0;
    long hz = -1;
    int status;

    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && !strcmp(argv[1], "--restore"))
    {
        CGRestorePermanentDisplayConfiguration();
        if (!(mode = CGDisplayCopyDisplayMode(display))) return 1;
        print_mode("restored", mode);
        CGDisplayModeRelease(mode);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--rate"))
        hz = OTHER_RATE;
    else if (argc > 2 || (argc == 2 && !parse_mode(argv[1], &width, &height, &hz)))
    {
        fprintf(stderr, "usage: hostmode [<width>x<height>[@<hz>] | --rate | --restore]\n");
        return 2;
    }
    if (!(original = CGDisplayCopyDisplayMode(display)))
    {
        printf("hostmode: CGDisplayCopyDisplayMode failed\n");
        return 1;
    }
    print_mode("original", original);
    if (hz == OTHER_RATE)
    {
        width = CGDisplayModeGetWidth(original);
        height = CGDisplayModeGetHeight(original);
    }
    if (!(mode = pick_mode(display, original, width, height, hz)))
    {
        printf("hostmode: no other mode\n");
        return 0;
    }
    if (set_mode(display, mode, "set", "not set"))
    {
        /* A display that refused the change, as a virtual one may, still has
         * the original mode, and setting it again could fail the same way. */
        if (reports_mode(display, original, "restored", NULL) ||
            !set_mode(display, original, "restored", "not restored"))
            status = 3;
        else
            status = 1;
        CGDisplayModeRelease(mode);
        CGDisplayModeRelease(original);
        return status;
    }
    wait_for_end();
    status = set_mode(display, original, "restored", "not restored");
    CGDisplayModeRelease(mode);
    CGDisplayModeRelease(original);
    return status;
}
