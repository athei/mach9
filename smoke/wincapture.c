/* The host program bundle-wine.sh builds to capture the window of a Wine
 * program by its window number, for the opengl and gdi cases of
 * smoke/otherwindow.c, for smoke/colorkey.c and for smoke/clientview.c:
 *
 *   wincapture <png> <quit file> <command>...
 *
 * It runs the command with its standard output on a pipe and copies each
 * line to its own. At the line that ends with " drawing", it finds
 * the on-screen window of layer 0 that the command's process owns, the
 * program's toplevel, captures it with screencapture(1) into <png> and
 * prints the color of two points of the capture at 60% of its height: at a
 * quarter of its width, in the left half, and at three quarters, in the
 * right one, as "wincapture: left <r> <g> <b>" and "wincapture: right
 * <r> <g> <b>". The window server may not show the program's last frame yet:
 * while both points have the same color, the window is captured again, at
 * most CAPTURES times, and "wincapture: one color in the first <n> captures"
 * says so. Two colors end the captures, also when one half still shows an
 * older frame. Then it creates the quit file, which ends the program, and exits
 * with the command's exit status once the command ends.
 *
 * A capture of another process's window needs the Screen Recording
 * permission of the app that runs the bundle step. Without it, it prints
 * "wincapture: no screen capture access" instead of the colors. Any other
 * failure prints "wincapture: failed: <why>"; the quit file is created in
 * every case, so the program does not wait for its own time limit. */

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* how often a window that shows one color is captured, and the pause in
 * microseconds between two captures */
#define CAPTURES 10
#define CAPTURE_PAUSE 250000

static int number(CFDictionaryRef dict, CFStringRef key)
{
    CFNumberRef value = CFDictionaryGetValue(dict, key);
    int ret = 0;

    if (value) CFNumberGetValue(value, kCFNumberIntType, &ret);
    return ret;
}

/* The number of the on-screen window of layer 0 that pid owns, or 0. */
static int find_window(pid_t pid)
{
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    CFIndex i;
    int ret = 0;

    if (!list) return 0;
    for (i = 0; i < CFArrayGetCount(list) && !ret; i++)
    {
        CFDictionaryRef dict = CFArrayGetValueAtIndex(list, i);

        if (number(dict, kCGWindowOwnerPID) == pid && !number(dict, kCGWindowLayer))
            ret = number(dict, kCGWindowNumber);
    }
    CFRelease(list);
    return ret;
}

/* Read the color at x and y, fractions of the image's width and height. */
static int read_color(CGImageRef image, double x, double y, unsigned char pixel[4])
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(pixel, 1, 1, 8, 4, space,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);

    CGColorSpaceRelease(space);
    if (!context) return 0;
    CGContextSetBlendMode(context, kCGBlendModeCopy);
    /* draw the image so that the point lands on the context's one pixel,
     * whose origin is at the bottom left */
    CGContextDrawImage(context, CGRectMake(-(CGFloat)(size_t)(x * width), -(CGFloat)(height - 1 - (size_t)(y * height)),
                                           width, height), image);
    CGContextRelease(context);
    return 1;
}

/* Capture the window into png and read the colors of its two points. */
static int capture_colors(int window, const char *png, unsigned char left[4], unsigned char right[4])
{
    char id[32], *argv[] = {"screencapture", "-x", "-o", id, (char *)png, NULL};
    CGImageSourceRef source;
    CGImageRef image = NULL;
    CFURLRef url;
    pid_t child;
    int status, ret;

    snprintf(id, sizeof(id), "-l%d", window);
    if (posix_spawn(&child, "/usr/sbin/screencapture", NULL, NULL, argv, environ) ||
        waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
    {
        printf("wincapture: failed: screencapture of window %d\n", window);
        return 0;
    }
    url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)png, strlen(png), false);
    if ((source = CGImageSourceCreateWithURL(url, NULL)))
    {
        image = CGImageSourceCreateImageAtIndex(source, 0, NULL);
        CFRelease(source);
    }
    CFRelease(url);
    ret = image && read_color(image, 0.25, 0.6, left) && read_color(image, 0.75, 0.6, right);
    if (!ret) printf("wincapture: failed: reading %s\n", png);
    if (image) CGImageRelease(image);
    return ret;
}

static void capture(pid_t pid, const char *png)
{
    unsigned char left[4] = {0}, right[4] = {0};
    int window = 0, i;

    if (!CGPreflightScreenCaptureAccess())
    {
        printf("wincapture: no screen capture access\n");
        return;
    }
    /* the window may take a moment to be listed */
    for (i = 0; i < 40 && !(window = find_window(pid)); i++) usleep(50000);
    if (!window)
    {
        printf("wincapture: failed: no window of pid %d\n", (int)pid);
        return;
    }
    for (i = 0; i < CAPTURES; i++)
    {
        if (i) usleep(CAPTURE_PAUSE);
        if (!capture_colors(window, png, left, right)) return;
        if (memcmp(left, right, 3)) break;
    }
    if (i) printf("wincapture: one color in the first %d captures\n", i);
    printf("wincapture: left %u %u %u\n", left[0], left[1], left[2]);
    printf("wincapture: right %u %u %u\n", right[0], right[1], right[2]);
}

int main(int argc, char **argv)
{
    posix_spawn_file_actions_t actions;
    char line[4096];
    int fds[2], status, fd;
    size_t len;
    FILE *out;
    pid_t pid;

    if (argc < 4)
    {
        fprintf(stderr, "usage: wincapture <png> <quit file> <command>...\n");
        return 2;
    }
    if (pipe(fds)) return 2;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    if (posix_spawnp(&pid, argv[3], &actions, NULL, argv + 3, environ))
    {
        perror("wincapture: posix_spawnp");
        return 2;
    }
    close(fds[1]);
    out = fdopen(fds[0], "r");
    while (fgets(line, sizeof(line), out))
    {
        fputs(line, stdout);
        fflush(stdout);
        len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (len >= 8 && !strcmp(line + len - 8, " drawing"))
        {
            capture(pid, argv[1]);
            if ((fd = open(argv[2], O_WRONLY | O_CREAT, 0644)) >= 0) close(fd);
            fflush(stdout);
        }
    }
    if (waitpid(pid, &status, 0) != pid) return 2;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
