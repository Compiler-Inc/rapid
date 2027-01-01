import Foundation
class K: NSObject {
  @objc func a() -> Int { 1 }
  @objc dynamic func b() -> Int { 2 }
  @objc dynamic var p: NSObject? = nil
  @objc var q: NSObject? = nil
  override var hash: Int { super.hash }
  class func cm() -> Int { 3 }
  @objc class func ocm() -> Int { 3 }
}
class L: K { override func a() -> Int { super.a() + 1 }; override func b() -> Int { super.b() }; override class func ocm() -> Int { super.ocm() } }
func t1(_ k: K) -> Int { k.a() }
func t2(_ k: K) -> Int { k.b() }
func t3(_ k: K) -> Int { k.hash }
func t4() -> Int { K.ocm() }
func t5(_ k: K.Type) -> Int { k.ocm() }
func t6(_ k: K, _ o: NSObject) { k.p = o }
func t7(_ k: K, _ o: NSObject) { k.q = o }
func t8() -> K { K() }
func t9(_ k: AnyObject) -> K? { k as? K }
func t10() -> AnyObject.Type { K.self }
