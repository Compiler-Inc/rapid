import AppKit
import Metal

func edges() -> String {
    let e = NSEdgeInsetsMake(1, 2, 3, 4)
    let r = NSMakeRect(10, 20, 30, 40)
    let i = NSInsetRect(r, 2, 3)
    return "\(e.top) \(e.left) \(e.bottom) \(e.right) \(r) \(NSMaxX(r)) \(NSMidY(r)) \(i)"
}

func ranges() -> String {
    let a = NSMakeRange(3, 9), b = NSRange(location: 7, length: 10)
    return "\(NSMaxRange(a)) \(NSLocationInRange(4, a)) \(NSEqualRanges(a, b)) \(NSUnionRange(a, b)) \(NSIntersectionRange(a, b))"
}

func regions() -> String {
    let r = MTLRegionMake2D(1, 2, 30, 40)
    let s = MTLSizeMake(4, 5, 6)
    let o = MTLOriginMake(7, 8, 9)
    let c = MTLClearColorMake(0.25, 0.5, 0.75, 1)
    return "\(r.origin.x) \(r.origin.y) \(r.origin.z) \(r.size.width) \(r.size.height) \(r.size.depth) \(s.depth) \(o.y) \(c.green)"
}

func points() -> String {
    let p = NSMakePoint(1.5, 2.5), q = NSMakeSize(3, 4)
    return "\(p) \(q) \(NSEqualPoints(p, NSPoint(x: 1.5, y: 2.5))) \(NSPointInRect(p, NSMakeRect(0, 0, 5, 5)))"
}
