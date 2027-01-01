import Foundation
import XPC
// Closures as C functions and blocks that are written into memory, and function types that are named with their module.
typealias Visit = @convention(c) (Int32, UnsafeMutablePointer<Int32>) -> Int32
let global: @convention(c) (Int32) -> Int32 = { $0 + 1 }
let record: (UInt32, Visit?, Int) = (0x74657374, { n, into in into.pointee += n; return into.pointee * 2 }, 5)
let nothing: Visit? = nil
nonisolated(unsafe) let reply: XPC.xpc_session_reply_handler_t = { a, b in print("reply") }
nonisolated(unsafe) let maybeReply: XPC.xpc_session_reply_handler_t? = { a, b in print("maybe") }
typealias Again = Foundation.sig_t
let signal: Again = { print("signal \($0)") }

struct Table {
    static let make: @convention(c) () -> Int32 = { 42 }
    var one: @convention(c) (Int32) -> Int32 = { $0 * 3 }
    var two: @convention(block) (Int32) -> Int32 = { $0 * 5 }
    let pair: (Visit, @convention(block) () -> Int) = ({ n, _ in n - 1 }, { 9 })
}

final class Keeper {
    var one: @convention(c) (Int32) -> Int32 = { $0 * 7 }
    var list: [@convention(c) (Int32) -> Int32] = [{ $0 }, { -$0 }]
    lazy var late: @convention(c) (Int32) -> Int32 = { $0 + 100 }
}

func run() {
    var sum: Int32 = 4
    print(global(1), record.0, record.1!(3, &sum), sum, record.2, nothing == nil)
    print(Table.make(), Table().one(2), Table().two(2), Table().pair.0(8, &sum), Table().pair.1())
    let k = Keeper()
    print(k.one(2), k.list.map { $0(6) }, k.late(1))
    k.one = { $0 * 11 }
    print(k.one(2))
    signal(2)
    let local: XPC.xpc_session_reply_handler_t = { _, _ in }
    print(type(of: local) == type(of: reply), maybeReply != nil)
}
