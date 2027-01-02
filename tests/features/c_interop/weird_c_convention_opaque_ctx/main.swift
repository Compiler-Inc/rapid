import Foundation
// @convention(c) function pointers, Unmanaged passRetained/takeRetainedValue, qsort-like callback
typealias CmpFn = @convention(c) (UnsafeRawPointer?, UnsafeRawPointer?) -> Int32

final class Payload {
    let text: String
    init(_ text: String) { self.text = text }
}

func invokeC(_ fn: CmpFn, _ a: Int32, _ b: Int32) -> Int32 {
    var x = a
    var y = b
    return withUnsafePointer(to: &x) { px in
        withUnsafePointer(to: &y) { py in
            fn(px, py)
        }
    }
}

let cmp: CmpFn = { pa, pb in
    let va = pa!.load(as: Int32.self)
    let vb = pb!.load(as: Int32.self)
    return va - vb
}
print("c=\(invokeC(cmp, 42, 10)) \(invokeC(cmp, 3, 9))")

var nums: [Int32] = [9, 1, 5, 3, 7, 2, 8, 4, 6, 0]
nums.withUnsafeMutableBufferPointer { buf in
    qsort(buf.baseAddress, buf.count, MemoryLayout<Int32>.stride) { pa, pb in
        let a = pa!.load(as: Int32.self)
        let b = pb!.load(as: Int32.self)
        return a < b ? -1 : (a > b ? 1 : 0)
    }
}
print("qsort=\(nums)")

let ptr = Unmanaged.passRetained(Payload("roundtrip")).toOpaque()
let back = Unmanaged<Payload>.fromOpaque(ptr).takeRetainedValue()
print("unm=\(back.text)")
