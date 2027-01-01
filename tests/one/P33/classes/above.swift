import Foundation
import SwiftUI

class Writer: JSONEncoder, @unchecked Sendable { var note: String = "note"; var level: Int8 = 3; func hello() -> String { "\(note) \(level)" } }
class WriterMore: Writer, @unchecked Sendable { var more: String = "more"; override func hello() -> String { "more " + super.hello() }; func last() -> Int { 51 } }
class WriterPlain: JSONEncoder, @unchecked Sendable {}
class WriterDated: JSONEncoder, @unchecked Sendable { var at: URL? = URL(string: "https://example.com/above"); var after: Int = 52 }
class WriterOf<T>: JSONEncoder, @unchecked Sendable { var nothing: () = (); var it: T?; var z: Int = 53; func get() -> T? { it } }
class WriterOfInt: WriterOf<Int>, @unchecked Sendable { var y: Int = 54; override func get() -> Int? { 55 + (super.get() ?? 0) } }
final class WriterOfSub<U>: WriterOf<U>, @unchecked Sendable { var held: Leaving = Leaving(56); override func get() -> U? { nil } }
private final class ReaderHidden: JSONDecoder, @unchecked Sendable { let a: [Int] = [57]; var nothing: () = () }
class Host: NSHostingController<Text> { var s: String = "host"; var n: Int = 58; var nothing: () = (); func k() -> Int { n + 1 } }
class HostMore: Host { var held: Leaving = Leaving(59); override func k() -> Int { super.k() * 2 } }
@objc(NamedHost) class HostNamed: NSHostingView<Text> { var q: Int = 60 }
class HostOf<V: View>: NSHostingController<V> { var s: String = "of"; func k() -> String { s + "!" } }

func above() {
    let a = WriterMore(); print(a.hello(), (a as Writer).hello(), a.last(), a.level, a.more, a.note, size(of: Writer.self), size(of: WriterMore.self))
    a.level = 4; a.note = "new"; a.outputFormatting = .sortedKeys
    print(a.hello(), String(data: try! a.encode(["b": 1, "a": 2]), encoding: .utf8)!, a is JSONEncoder, type(of: a), WriterPlain.self)
    let d = WriterDated(); print(d.at!, d.after, size(of: WriterDated.self))
    let i = WriterOfInt(); i.it = 1; print(i.get()!, i.y, i.z, i.it!, (i as WriterOf<Int>).get()!, size(of: WriterOfInt.self))
    let s = WriterOfSub<String>(); s.it = "it"; print(s.get() ?? "none", s.it!, s.z, s.held.n, size(of: WriterOfSub<String>.self), size(of: WriterOf<Int8>.self))
    print(ReaderHidden().a, try! ReaderHidden().decode([Int].self, from: Data("[1,2]".utf8)))
}
@MainActor func aboveHosts() {
    let h = HostMore(rootView: Text("a")); print(h.k(), h.s, h.n, h.held.n, h is NSViewController, NSStringFromClass(HostMore.self))
    let n = HostNamed(rootView: Text("b")); n.q += 1; print(n.q, NSStringFromClass(HostNamed.self), n.isKind(of: NSView.self))
    let o = HostOf(rootView: Text("c")); print(o.k(), o.s); print(NSClassFromString("NamedHost") != nil)
}

/// Only the runtime knows where these are too, but it is the same for each type.
class Listing<V>: JSONDecoder, @unchecked Sendable {
    var seen: [V] = []
    let limit: Int = 1
    let nothing: () = ()
    final var when: Date?
    let last: Int = 2
}
class Holding<V>: JSONDecoder, @unchecked Sendable {
    var one: V?
    let limit: Int = 1
    let nothing: () = ()
}
class ListingMore<V>: Listing<V>, @unchecked Sendable { let limit2: Int = 1 }
class ListingInts<V>: Listing<Int>, @unchecked Sendable { let limit3: Int = 1 }
class HoldingMore<V>: Holding<V>, @unchecked Sendable { let limit4: Int = 1 }
class HoldingInts<V>: Holding<Int>, @unchecked Sendable { let limit5: Int = 1 }
class Stamped<V> {
    var seen: [V] = []
    let when: Date? = nil
    let last: Int = 2
}
class HostInts<V>: NSHostingController<Text> { let own: Int = 1; var seen: [V] = [] }
class HostOfMore<V: View>: HostOf<V> { let more: Int = 1 }
class HostOfText<V>: HostOf<Text> { let less: Int = 1 }
