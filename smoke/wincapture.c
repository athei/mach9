/* The host program bundle-wine.sh builds to capture the window of a Wine
 * program by its window number, for the opengl and gdi cases of
 * smoke/otherwindow.c and for smoke/colorkey.c:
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
 * <r> <g> <b>". Then it creates the quit file, which ends the program, and
 * exits with the command's exit status once the command ends.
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

/* Print the color at x and y, fractions of the image's width and height. */
static int print_color(CGImageRef image, const char *name, double x, double y)
{
    unsigned char pixel[4] = {0};
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(pixel, 1, 1, 8, 4, space,
                                                 kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);

    CGColorSpaceRelease(space);
    if (!context) return 0;
    /* draw the image so that the point lands on the context's one pixel,
     * whose origin is at the bottom left */
    CGContextDrawImage(context, CGRectMake(-(CGFloat)(size_t)(x * width), -(CGFloat)(height - 1 - (size_t)(y * height)),
                                           width, height), image);
    CGContextRelease(context);
    printf("wincapture: %s %u %u %u\n", name, pixel[0], pixel[1], pixel[2]);
    return 1;
}

static void capture(pid_t pid, const char *png)
{
    char id[32], *argv[] = {"screencapture", "-x", "-o", id, (char *)png, NULL};
    CGImageSourceRef source;
    CFURLRef url;
    CGImageRef image = NULL;
    pid_t child;
    int window = 0, status, i;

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
    snprintf(id, sizeof(id), "-l%d", window);
    if (posix_spawn(&child, "/usr/sbin/screencapture", NULL, NULL, argv, environ) ||
        waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status))
    {
        printf("wincapture: failed: screencapture of window %d\n", window);
        return;
    }
    url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)png, strlen(png), false);
    if ((source = CGImageSourceCreateWithURL(url, NULL)))
    {
        image = CGImageSourceCreateImageAtIndex(source, 0, NULL);
        CFRelease(source);
    }
    CFRelease(url);
    if (!image || !print_color(image, "left", 0.25, 0.6) || !print_color(image, "right", 0.75, 0.6))
        printf("wincapture: failed: reading %s\n", png);
    if (image) CGImageRelease(image);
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
