import Foundation

/// What the runtime knows about the methods of a class itself.
func methodTypes(_ type: AnyClass) -> [String] {
    var count: UInt32 = 0
    var lines: [String] = []
    guard let list = class_copyMethodList(type, &count) else { return lines }
    for i in 0..<Int(count) {
        guard let types = method_getTypeEncoding(list[i]) else { continue }
        lines.append(NSStringFromSelector(method_getName(list[i])) + " " + String(cString: types))
    }
    free(list)
    return lines.sorted()
}
