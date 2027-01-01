// Verify the runtime error observer receives a valid, retainable Error box
// matching the thrown error (not garbage from a shifted stack pointer).
import Foundation

nonisolated(unsafe) var heard = 0
nonisolated(unsafe) var observed: [String] = []

typealias Listener = @convention(c) (UnsafeRawPointer?) -> Void
let everywhere = UnsafeMutableRawPointer(bitPattern: -2)
guard let slot = dlsym(everywhere, "_swift_willThrow") else {
    fatalError("missing _swift_willThrow")
}
slot.assumingMemoryBound(to: Listener?.self).pointee = { ptr in
    heard += 1
    guard let ptr else {
        observed.append("nil")
        return
    }
    let obj = Unmanaged<AnyObject>.fromOpaque(ptr).retain().takeRetainedValue()
    let err = obj as! Error
    observed.append(String(describing: err))
}

func check(_ label: String, _ body: () throws -> Void) {
    heard = 0
    observed = []
    do {
        try body()
        print(label, "ok", heard, observed.joined(separator: ","))
    } catch {
        print(label, "caught", heard, observed.joined(separator: ","), String(describing: error))
    }
}

check("init") {
    _ = try Validated(bytes: ArraySlice([65, 200, 66]))
}
check("generic") {
    try throwGeneric(DetailError(message: "gen", code: 7))
}
check("nserror") {
    try rethrowNSError(99)
}
check("valid-init") {
    _ = try Validated(bytes: ArraySlice([65, 66]))
}
