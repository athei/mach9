/* The host program bundle-wine.sh builds to count the IOSurfaces a Wine program
 * has at points the program chooses, for smoke/layers.c:
 *
 *   surfaces <room> <command>...
 *
 * It runs the command with pipes as its standard input and output and copies
 * each line of the output to its own. At a line that ends with " count" it
 * prints "surfaces: <n> after <ms> ms", the number of memory regions of the
 * command's process that the kernel tags as an IOSurface's, and writes an empty
 * line to its standard input, on which the program goes on. From the second
 * such line on it counts again while there are more than <room> more than at
 * the first, for up to HELD_WAIT: the compositor can hold the last presents of
 * a covered window. A Metal layer keeps its drawables' surfaces. The kernel
 * lists the regions of a process to its user, also for a signed one with the
 * hardened runtime, whose heap no tool can read.
 *
 * It exits with the command's exit status, or with 2 when it could not run the
 * command or read its regions. */

#include <errno.h>
#include <libproc.h>
#include <mach/vm_statistics.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* Milliseconds */
#define HELD_WAIT 5000
#define RECOUNT_PAUSE 100

/* The number of IOSurface regions of a process, or -1 when it cannot be read. */
static int count_surfaces(pid_t pid)
{
    struct proc_regioninfo region;
    uint64_t address = 0;
    int regions = 0, surfaces = 0;

    errno = 0;
    while (proc_pidinfo(pid, PROC_PIDREGIONINFO, address, &region, sizeof(region)) == sizeof(region))
    {
        regions++;
        if (region.pri_user_tag == VM_MEMORY_IOSURFACE) surfaces++;
        address = region.pri_address + region.pri_size;
    }
    /* past the last region it fails with EINVAL */
    return regions && errno == EINVAL ? surfaces : -1;
}

static unsigned int now_ms(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000;
}

int main(int argc, char **argv)
{
    static const char suffix[] = " count";
    posix_spawn_file_actions_t actions;
    int in[2], out[2], status, ret, error = 0, most = -1;
    char line[4096];
    size_t len;
    FILE *lines;
    pid_t pid;

    if (argc < 3)
    {
        fprintf(stderr, "usage: surfaces <room> <command>...\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    if (pipe(in) || pipe(out)) return 2;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_addclose(&actions, in[0]);
    posix_spawn_file_actions_addclose(&actions, in[1]);
    posix_spawn_file_actions_addclose(&actions, out[0]);
    posix_spawn_file_actions_addclose(&actions, out[1]);
    if ((ret = posix_spawnp(&pid, argv[2], &actions, NULL, argv + 2, environ)))
    {
        fprintf(stderr, "surfaces: posix_spawnp: %s\n", strerror(ret));
        return 2;
    }
    close(in[0]);
    close(out[1]);
    lines = fdopen(out[0], "r");
    while (fgets(line, sizeof(line), lines))
    {
        fputs(line, stdout);
        line[strcspn(line, "\r\n")] = 0;
        len = strlen(line);
        if (len >= sizeof(suffix) - 1 && !strcmp(line + len - (sizeof(suffix) - 1), suffix))
        {
            unsigned int start = now_ms();
            int count = count_surfaces(pid);

            while (most >= 0 && count > most && now_ms() - start < HELD_WAIT)
            {
                usleep(RECOUNT_PAUSE * 1000);
                count = count_surfaces(pid);
            }
            if (count < 0)
            {
                perror("surfaces: proc_pidinfo");
                error = 2;
            }
            else
            {
                printf("surfaces: %d after %u ms\n", count, now_ms() - start);
                if (most < 0) most = count + atoi(argv[1]);
            }
            if (write(in[1], "\n", 1) != 1) error = 2;
        }
        fflush(stdout);
    }
    if (waitpid(pid, &status, 0) != pid) return 2;
    if (error) return error;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
