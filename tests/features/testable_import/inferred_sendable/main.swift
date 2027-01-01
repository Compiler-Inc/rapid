@testable import Lib

func accept<T: Sendable>(_ value: T) -> Bool { true }

let t = Ticket(code: "A1", count: 2)
let s = State.ready(t)
print(accept(t), accept(s), t.code, t.count)
