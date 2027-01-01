import Foundation

func makeHost(_ name: String) -> CFHost {
    return CFHostCreateWithName(kCFAllocatorDefault, name as CFString).takeUnretainedValue()
}

let host = makeHost("localhost")
let box: Any = host
print(box is CFHost)
print(CFGetTypeID(host) == CFHostGetTypeID())
