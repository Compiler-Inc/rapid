@_implementationOnly import TimeShim
import Darwin.C
import struct Darwin.time_t

public final class Stamp {
    public var epoch: time_t {
        shim_epoch()
    }
}
