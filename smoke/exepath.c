/* The host program bundle-wine.sh builds to see the path a Wine process runs
 * from. It starts the command it is given, and until the command exits
 * prints each new executable path the kernel holds for it: the path of its
 * last exec, as dyld and CFBundle see it, which keeps a symlink such as
 * bin/wine unresolved. It exits with the command's status, or 1 if it could
 * not start it. */

#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* The executable path of pid into buf, from the head of KERN_PROCARGS2: argc,
 * then the path. 0 when the process has gone or cannot be read. */
static int exec_path(pid_t pid, char *args, size_t max, char *buf, size_t size)
{
    int mib[3] = { CTL_KERN, KERN_PROCARGS2, pid };
    size_t len = max;

    if (sysctl(mib, 3, args, &len, NULL, 0) || len <= sizeof(int)) return 0;
    args[len - 1] = 0;
    snprintf(buf, size, "%s", args + sizeof(int));
    return 1;
}

int main(int argc, char **argv)
{
    int mib[2] = { CTL_KERN, KERN_ARGMAX }, status, max;
    size_t len = sizeof(max);
    char path[4096], last[4096] = "", *args;
    pid_t pid, waited;

    if (argc < 2 || sysctl(mib, 2, &max, &len, NULL, 0) || !(args = malloc(max)))
    {
        fprintf(stderr, "usage: exepath <command> [<argument>...]\n");
        return 1;
    }
    if ((status = posix_spawn(&pid, argv[1], NULL, NULL, argv + 1, environ)))
    {
        fprintf(stderr, "exepath: %s: %s\n", argv[1], strerror(status));
        return 1;
    }
    while ((waited = waitpid(pid, &status, WNOHANG)) == 0)
    {
        if (exec_path(pid, args, max, path, sizeof(path)) && strcmp(path, last))
        {
            printf("exec path: %s\n", path);
            fflush(stdout);
            strcpy(last, path);
        }
        usleep(1000);
    }
    if (waited < 0)
    {
        perror("exepath: waitpid");
        return 1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}
