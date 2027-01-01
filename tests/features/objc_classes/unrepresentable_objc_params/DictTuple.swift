import Foundation

class DictTupleHost: NSObject {
    @objc func f(_ x: [String: (Int, Int)]) {}
}
