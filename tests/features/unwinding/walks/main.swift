import Foundation

// The tables for unwinding, which an exception follows, have to lead through the same frames as the chain of x29.
@_silgen_name("_Unwind_Backtrace")
func unwind(_ step: @convention(c) (OpaquePointer, UnsafeMutableRawPointer?) -> Int32, _ data: UnsafeMutableRawPointer?) -> Int32
@_silgen_name("_Unwind_GetIP")
func address(_ frame: OpaquePointer) -> UInt

nonisolated(unsafe) var tables: [UInt] = []

@inline(never)
func walk(_ what: String) {
    tables = []
    _ = unwind({ frame, _ in
        tables.append(address(frame))
        return 0
    }, nil)
    let chain = Thread.callStackReturnAddresses.map(\.uintValue)
    // The first one is this function, at another place each time. Below main is the loader, which has no table.
    guard tables.count > 1, let first = chain.firstIndex(of: tables[1]) else {
        print(what, "the tables end at once")
        return
    }
    let left = Array(chain[first...]), right = Array(tables.dropFirst())
    print(what, left == right || Array(left.dropLast()) == right ? "same" : "\(left.count) frames, \(right.count) in the tables")
}

print(all(walk))
