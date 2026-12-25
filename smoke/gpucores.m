/*
 * The number of cores of the default GPU, for the smoke programs that need it.
 * Build it with the program, without ARC, and with the frameworks Foundation,
 * IOKit and Metal. mtl_device_core_count is the function of KosmicKrisp's Metal
 * bridge.
 */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <Metal/Metal.h>

#include <stdint.h>

typedef void mtl_device;

static uint32_t
mtl_device_core_count(mtl_device *dev)
{
   @autoreleasepool {
      id<MTLDevice> device = (id<MTLDevice>)dev;
      int32_t core_count = 0;

      /* Metal has no query for this, the driver's registry entry does. The
       * lookup consumes the matching dictionary. */
      io_service_t entry = IOServiceGetMatchingService(
         kIOMainPortDefault, IORegistryEntryIDMatching(device.registryID));
      if (entry == IO_OBJECT_NULL)
         return 0u;

      CFTypeRef value = IORegistryEntryCreateCFProperty(
         entry, CFSTR("gpu-core-count"), kCFAllocatorDefault, 0);
      IOObjectRelease(entry);
      if (value == NULL)
         return 0u;

      if (CFGetTypeID(value) != CFNumberGetTypeID() ||
          !CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type,
                            &core_count))
         core_count = 0;
      CFRelease(value);

      return core_count > 0 ? (uint32_t)core_count : 0u;
   }
}

/* 0 if the system does not tell. */
uint32_t gpu_cores(void)
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    uint32_t cores = device ? mtl_device_core_count(device) : 0;

    [device release];
    return cores;
}
