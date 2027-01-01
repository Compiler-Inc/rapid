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

for c in [Thing.self, Methods.self, Values.self, Lists2.self] as [AnyClass] { show(c) }
Thing().named()
