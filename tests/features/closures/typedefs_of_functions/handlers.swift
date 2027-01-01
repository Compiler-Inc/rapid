import Foundation
// The name that a header gives to a pointer to a function is a C function, one word, and may be shared by all code; the name
// of a block is a function of Swift.
let handler: sig_t = { n in print("signal", n) }
let named: Foundation.sig_t = { n in print("named", n * 2) }

struct Table {
    var first: sig_t
    var second: sig_t?
    var ranks: Comparator
}

func install(_ h: @escaping sig_t) -> sig_t {
    h(1)
    return h
}

func run() {
    print(MemoryLayout<sig_t>.size, MemoryLayout<Table>.size, MemoryLayout<Comparator>.size)
    install(handler)(30)
    install(named)(30)
    let t = Table(first: handler, second: nil, ranks: { _, _ in .orderedDescending })
    t.first(3)
    print(t.second == nil, t.ranks("a", "b").rawValue)
    let again = t.first
    again(4)
    var later: sig_t?
    print(later == nil)
    later = { print("later", $0) }
    later?(5)
}
