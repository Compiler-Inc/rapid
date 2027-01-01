import Foundation

// The fault shows only where the scheduler of tests/stress/chaos.c is switched on, so that the case itself is right.
print(await work(disturbed: ProcessInfo.processInfo.environment["CHAOS"] != nil))
