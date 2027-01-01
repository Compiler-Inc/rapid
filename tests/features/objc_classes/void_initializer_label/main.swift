import Foundation
class A: NSObject {
    @objc convenience init(token: ()) { self.init() }
}
print(type(of: A(token: ())))
