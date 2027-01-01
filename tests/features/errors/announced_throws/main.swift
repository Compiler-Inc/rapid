// The runtime tells a listener of every error where it begins, not where it is passed on. Test libraries hang there.
import Foundation

nonisolated(unsafe) var heard = 0
typealias Listener = @convention(c) (UnsafeRawPointer?) -> Void
let everywhere = UnsafeMutableRawPointer(bitPattern: -2)
for name in ["_swift_willThrow", "_swift_willThrowTypedImpl"] {
    guard let slot = dlsym(everywhere, name) else { continue }     // the second is not in every system
    slot.assumingMemoryBound(to: Listener?.self).pointee = { _ in heard += 1 }
}

func told(_ what: String, _ body: () -> Void) {
    heard = 0
    body()
    print(what, heard)
}

told("throw") { try? plain() }
told("passed on") { try? passed() }
told("thrown again") { try? twice() }
told("no clause fits") { try? notMine() }
told("generic, as any Error") { try? converted(Plain()) }
told("in a do") { inside(Kind.one) }
told("rethrows") { try? again(closure(1)) }
told("init") { _ = try? Fails(2) }
told("init without an error") { _ = try? Fails(0) }
told("from Objective-C") { try? fromObjC(Files(), 3) }
told("nothing from Objective-C") { try? fromObjC(Files(), 0) }
told("as an Optional") { print(optional(Files(), 1)) }
if #available(macOS 15.0, iOS 18.0, *) {
    told("typed enum") { try? typed() }
    told("typed object") { try? typedObject() }
    told("typed parameter") { try? typedAny(Plain()) }
    told("widened") { try? widened() }
}
