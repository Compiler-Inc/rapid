import Foundation
@objc protocol Emp: AnyObject {}
@objc protocol X1 {}
typealias Both = X1 & Emp
class A5: NSObject, Both {}
