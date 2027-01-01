import Readings

func report(_ flag: UnsafePointer<Bool>, _ byte: UnsafePointer<UInt8>, _ count: UnsafePointer<Int>) {
    print(sample(flag, 1), sample(byte, 2), sample(count))
    print(check_flag(flag), combined(byte, count))
}

var flag = true
var byte: UInt8 = 5
var count = 42
report(&flag, &byte, &count)
