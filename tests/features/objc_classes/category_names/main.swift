import Foundation

func lines(_ c: AnyClass, _ side: String) -> [String] {
    var count: UInt32 = 0
    var out: [String] = []
    if let all = class_copyMethodList(c, &count) {
        for i in 0..<Int(count) { out.append("  \(side) method \(NSStringFromSelector(method_getName(all[i])))") }
    }
    count = 0
    if let all = class_copyPropertyList(c, &count) {
        for i in 0..<Int(count) { out.append("  \(side) property \(String(cString: property_getName(all[i])))") }
    }
    return out.sorted()
}

func show(_ c: AnyClass) {
    print(NSStringFromClass(c))
    for line in lines(c, "-") + lines(object_getClass(c)!, "+") { print(line) }
    var count: UInt32 = 0
    var names: [String] = []
    if let all = class_copyProtocolList(c, &count) { for i in 0..<Int(count) { names.append(NSStringFromProtocol(all[i])) } }
    for name in names.sorted() { print("  protocol", name) }
}
for c in [First.self, Last.self, Numbered.self, Full.self, Piece.self, Half.self] as [AnyClass] { show(c) }
for o in [First(), Last(), Numbered()] { for s in ["one", "two", "three"] { o.perform(Selector((s))) } }
for s in ["four", "five", "six"] { First().perform(Selector((s))) }
let full = Full()
for s in ["left", "right"] { full.perform(Selector((s))) }
for s in ["makeLeft", "makeRight"] { (Full.self as AnyObject).perform(Selector((s))) }
print(full.value(forKey: "leftValue")!, full.value(forKey: "rightValue")!, Full.leftKind, Full.rightKind)
print((full as AnyObject) is Left, (full as AnyObject) is Right)
print(full.markOne(), full.markTwo(), full.responds(to: Selector(("markOne"))), full.responds(to: Selector(("markTwo"))))
