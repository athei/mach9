/* gpu-state <seconds>: until it is killed, write every <seconds> one line
 * "<from> <to> <idle> <state>": two times in seconds since 1970, the share of
 * the time between them that the GPU was off, and the mean number of its
 * performance state (P1, P2 and so on) while it was on. A higher state has a
 * higher clock. The numbers come from IOReport, which has no public header. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct IOReportSubscription *IOReportSubscriptionRef;
extern CFMutableDictionaryRef IOReportCopyChannelsInGroup(CFStringRef, CFStringRef, uint64_t, uint64_t, uint64_t);
extern IOReportSubscriptionRef IOReportCreateSubscription(void *, CFMutableDictionaryRef, CFMutableDictionaryRef *,
                                                          uint64_t, CFTypeRef);
extern CFDictionaryRef IOReportCreateSamples(IOReportSubscriptionRef, CFMutableDictionaryRef, CFTypeRef);
extern CFDictionaryRef IOReportCreateSamplesDelta(CFDictionaryRef, CFDictionaryRef, CFTypeRef);
extern CFStringRef IOReportChannelGetChannelName(CFDictionaryRef);
extern int IOReportStateGetCount(CFDictionaryRef);
extern CFStringRef IOReportStateGetNameForIndex(CFDictionaryRef, int);
extern int64_t IOReportStateGetResidency(CFDictionaryRef, int);

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

static void print_states(CFDictionaryRef channel, double from, double to)
{
    double off = 0, on = 0, sum = 0;
    char name[16];

    for (int i = 0; i < IOReportStateGetCount(channel); i++)
    {
        double time = IOReportStateGetResidency(channel, i);
        CFStringRef state = IOReportStateGetNameForIndex(channel, i);
        if (!state || !CFStringGetCString(state, name, sizeof(name), kCFStringEncodingUTF8)) continue;
        if (name[0] == 'P')
        {
            on += time;
            sum += time * atoi(name + 1);
        }
        else off += time;
    }
    if (on > 0) printf("%.3f %.3f %.3f %.2f\n", from, to, off / (off + on), sum / on);
}

int main(int argc, char **argv)
{
    double step = argc == 2 ? atof(argv[1]) : 0, from, to;
    CFMutableDictionaryRef channels, subscribed = NULL;
    IOReportSubscriptionRef subscription;
    CFDictionaryRef old, new, delta;
    CFArrayRef list;

    if (step <= 0)
    {
        fprintf(stderr, "Usage: gpu-state <seconds>\n");
        return 2;
    }
    channels = IOReportCopyChannelsInGroup(CFSTR("GPU Stats"), CFSTR("GPU Performance States"), 0, 0, 0);
    subscription = channels ? IOReportCreateSubscription(NULL, channels, &subscribed, 0, NULL) : NULL;
    if (!subscription)
    {
        fprintf(stderr, "gpu-state: macOS reports no GPU performance states\n");
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!(old = IOReportCreateSamples(subscription, subscribed, NULL)))
    {
        fprintf(stderr, "gpu-state: macOS gives no sample of the GPU's performance states\n");
        return 1;
    }
    from = now();
    for (;;)
    {
        usleep(step * 1e6);
        /* The next line then has the time of this one too. */
        if (!(new = IOReportCreateSamples(subscription, subscribed, NULL))) continue;
        to = now();
        delta = IOReportCreateSamplesDelta(old, new, NULL);
        list = delta ? CFDictionaryGetValue(delta, CFSTR("IOReportChannels")) : NULL;
        for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++)
        {
            CFDictionaryRef channel = CFArrayGetValueAtIndex(list, i);
            CFStringRef name = IOReportChannelGetChannelName(channel);
            if (name && CFEqual(name, CFSTR("GPUPH"))) print_states(channel, from, to);
        }
        if (delta) CFRelease(delta);
        CFRelease(old);
        old = new;
        from = to;
    }
}
