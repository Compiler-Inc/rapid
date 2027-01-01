import Foundation
extension String {
    func alternate() -> NSString { self as NSString }
    func double() -> String { self + self }
}
extension NSString {
    func alternate() -> String { self as String }
    func amount() -> Int { length }
}
let text = "yes"
print(text.alternate().double())
print(text.alternate().amount())
print(text.alternate().unicodeScalars.count)
