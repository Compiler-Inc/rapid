import Foundation

struct T { var a: Int }

class ClosureStructHost: NSObject {
    @objc func f(_ fn: (T) -> Int) {}
}
