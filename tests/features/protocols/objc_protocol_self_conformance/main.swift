import Foundation
@objc public protocol SelfBoxable {
    func tag() -> Int
}
public struct Holder<T> {
    public func unwrap(_ value: T) -> T { value }
}
public func makeHolder<T: SelfBoxable>(_ x: T?) -> Holder<T> {
    Holder<T>()
}
final class Box: NSObject, SelfBoxable {
    func tag() -> Int { 7 }
}
func check(_ expected: SelfBoxable?, _ actual: SelfBoxable) -> Int {
    makeHolder(expected).unwrap(actual).tag()
}
let b = Box()
print(check(b, b))
