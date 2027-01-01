// The stock side of captures.ir: what blocks may take, capture and return.
import Foundation

nonisolated(unsafe) var alive = 0
nonisolated(unsafe) var failures = 0

final class Counted {
    let value: Int
    init(_ value: Int) { self.value = value; alive += 1 }
    deinit { alive -= 1 }
}
@objc(P30Named) class Named: NSObject {}
func check(_ got: @autoclosure () -> Bool, _ what: String) {
    if !got() { failures += 1; print("FAILED:", what) }
}

typealias Plain = @convention(block) (Int) -> Int
typealias Numbers = @convention(block) (Bool, Double, Float, UInt8, Int16, Int32, UInt) -> Bool
typealias Pointers = @convention(block) (AnyObject, AnyClass, Selector, UnsafeMutablePointer<ObjCBool>, UnsafePointer<CChar>,
                                         UnsafeRawPointer?, Named) -> Double

@_silgen_name("host_numbers") func hostNumbers(_ kept: AnyObject, _ a: Bool, _ b: Double, _ c: Float, _ d: UInt8, _ e: Int16,
                                                      _ f: Int32, _ g: UInt) -> Bool {
    (kept as! Counted).value == 8 && a && b == 1.5 && c == -2.5 && d == 255 && e == -300 && f == -70_000 && g == .max
}
@_silgen_name("host_pointers") func hostPointers(_ kept: AnyObject, _ a: AnyObject, _ b: AnyClass, _ c: Selector,
                                                 _ d: UnsafeMutablePointer<ObjCBool>, _ e: UnsafePointer<CChar>, _ f: UnsafeRawPointer?,
                                                 _ g: Named) -> Double {
    let same = a === kept && b == Named.self && c == NSSelectorFromString("x:") && String(cString: e) == "text" && f == nil && type(of: g) == Named.self
    d.pointee = true
    return same ? 2.5 : 0
}
@_silgen_name("host_block") func hostBlock(_ f: Plain) -> Int { f(1) + f(2) }
@_silgen_name("host_aligned") func hostAligned(_ p: UnsafePointer<SIMD2<Int64>>, _ n: Int) -> Int {
    check(UInt(bitPattern: p) % 16 == 0, "the alignment of a captured value")
    return Int(p.pointee.x) * n + Int(p.pointee.y)
}

@_silgen_name("make_numbers") func makeNumbers(_ o: AnyObject) -> Numbers
@_silgen_name("make_pointers") func makePointers(_ o: AnyObject) -> Pointers
@_silgen_name("make_three") func makeThree(_ f: @escaping (Int) -> Int, _ o: AnyObject, _ n: Int8) -> Plain
@_silgen_name("lend_block") func lendBlock(_ f: @escaping (Int) -> Int, _ o: AnyObject) -> Int
@_silgen_name("make_aligned") func makeAligned(_ p: UnsafePointer<SIMD2<Int64>>) -> Plain
@_silgen_name("_Block_signature") func blockSignature(_ block: AnyObject) -> UnsafePointer<CChar>?

func same(_ ours: AnyObject, _ stock: AnyObject) {
    let a = String(cString: blockSignature(ours)!), b = String(cString: blockSignature(stock)!)
    check(a == b, "\(a) is not \(b)")
    /* what kind of block it is; the other bits count the owners */
    func kind(_ block: AnyObject) -> UInt32 { UnsafeRawPointer(Unmanaged.passUnretained(block).toOpaque()).load(fromByteOffset: 8, as: UInt32.self) & 0x7600_0000 }
    check(kind(ours) == kind(stock), "the flags of a block")
}

func round() {
    autoreleasepool {
        let object = Counted(8)
        let numbers = makeNumbers(object), stockNumbers: Numbers = { _, _, _, _, _, _, _ in false }
        check(numbers(true, 1.5, -2.5, 255, -300, -70_000, .max) && !numbers(false, 1.5, -2.5, 255, -300, -70_000, .max), "numbers")
        same(numbers as AnyObject, stockNumbers as AnyObject)

        let pointers = makePointers(object), stockPointers: Pointers = { _, _, _, _, _, _, _ in 0 }
        var stop = ObjCBool(false)
        check(pointers(object, Named.self, NSSelectorFromString("x:"), &stop, "text", nil, Named()) == 2.5 && stop.boolValue, "pointers")
        same(pointers as AnyObject, stockPointers as AnyObject)

        let three = makeThree({ $0 * object.value }, Counted(1), 3)
        check(alive == 2 && three(5) == 40 && hostBlock(three) == 24, "three captured values")
        check(lendBlock({ $0 + object.value }, object) == 19, "a block on the stack")
        var pair = SIMD2<Int64>(3, 4)
        let aligned = makeAligned(&pair)
        check(aligned(10) == 34, "a captured value with an alignment")
    }
}

for _ in 0..<500 { round() }
check(alive == 0, "\(alive) objects are left")
print(failures == 0 ? "P30 captures: passed" : "P30 captures: \(failures) failed")
if failures != 0 { fatalError() }
