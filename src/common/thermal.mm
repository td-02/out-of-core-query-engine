// Coarse thermal state from Foundation: 0 nominal, 1 fair, 2 serious, 3 critical.
// It is the only thermal signal macOS gives without root; for per-cluster
// clock speeds and power, run scripts/powermetrics.sh alongside a benchmark.
#import <Foundation/Foundation.h>

extern "C" int pm_thermal_state(void) {
  @autoreleasepool {
    return (int)[[NSProcessInfo processInfo] thermalState];
  }
}
