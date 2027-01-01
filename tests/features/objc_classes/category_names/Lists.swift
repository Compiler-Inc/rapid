import Foundation

@objc protocol Left { func left() }
@objc protocol Right { func right() }

class Full: NSObject {}
@objc(M) extension Full: Left {
    func left() { print("left") }
    @objc static func makeLeft() { print("make left") }
    @objc var leftValue: Int { 1 }
    @objc static var leftKind: Int { 2 }
}
extension Full: Right {
    func right() { print("right") }
    @objc static func makeRight() { print("make right") }
    @objc var rightValue: Int { 3 }
    @objc static var rightKind: Int { 4 }
}
