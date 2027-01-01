func show(_ name: String, _ body: () throws -> Any) {
    do {
        print(name, try body())
    } catch {
        print(name, "failed:", error)
    }
}

show("doubled") { try doubled([1, 2]) }
show("doubled") { try doubled([1, 9, 10]) }
show("kept") { try kept([3]) }
show("kept") { try kept([7]) }
show("passed") { try passed([1]) { $0 - 4 } }
show("passed") { try passed([1]) { try checked($0 + 5) } }
show("one") { try one(1)! }
show("one") { try one(8)! }
show("one") { try one(nil) == nil }
show("flat") { try flat(2)! }
show("flat") { try flat(8)! }
show("forwarded") { try forwarded(1) }
show("forwarded") { try forwarded(11) }
show("small") { try small { () throws(TooLarge) in throw TooLarge(value: 1) } }
show("wide") { try wide { () throws(Position) in throw Position(line: 1, column: 2, offset: 3, length: 4, text: "end") } }
show("never") { never() }
show("later") { try later(3) }
show("later") { try later(33) }
