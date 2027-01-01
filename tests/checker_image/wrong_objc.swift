import Foundation
@objc protocol Speaking { @objc optional func rest() -> String; @objc optional var size: Int { get } }
protocol Plain {}
class Own: NSObject { @objc func one() {} }
class Other { func responds(to s: Selector) -> Bool { true } }
let a: Protocol = Plain.self
func f(_ t: any Speaking.Type) -> Protocol { t }
func g(_ s: any Speaking) -> String { s.rest() }
func h(_ s: any Speaking) -> Int { s.size }
let b: Protocol = NSObject.self
let c: Bool = Other.responds(to: #selector(Own.one))
func i(_ s: any Speaking) -> String { s.rest?() }
let insets = NSEdgeInsets(top: 1, left: 2, bottom: 3)
let d: Bool = NSArray.contains(1)
func k(_ a: NSArray) -> Bool { NSArray.contains(a)(1) && a.contains(1) }
func j(_ s: String?) -> Int { s.count }
class Quiet: NSObject, Speaking {}
func l(_ q: Quiet) -> Int { q.size }
