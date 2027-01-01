import Foundation

struct S { var a: Int }

class DictStructHost: NSObject {
    @objc func f(_ d: [String: S]) {}
}
