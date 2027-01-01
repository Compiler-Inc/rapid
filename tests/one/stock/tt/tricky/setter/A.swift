@MainActor private(set) var updates = 0
private(set) nonisolated(unsafe) var plain = [1]
private(set) var made: Int { get { 1 } set { } }
struct S { private(set) var n = 1; @MainActor private(set) static var m = 2; private(set) var h: Int { get { 1 } set { } } }
@MainActor func bump() { updates += 1 }
