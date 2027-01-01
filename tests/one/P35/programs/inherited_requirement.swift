import Foundation
@objc protocol P1 { func m1(_ x: Int) -> String }
@objc protocol P2: P1 {}
class B: NSObject, P2 { func m1(_ x: Int) -> String { "" } }
