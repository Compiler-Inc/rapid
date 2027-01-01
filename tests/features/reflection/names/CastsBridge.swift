import Foundation
class O21: NSObject { var a = 1 }
func ob21(_ x: Any) -> AnyObject { x as AnyObject }
func runCastsBridge() {
  let xs: [Any] = [1, "s", [1, 2], ["a": 1], true, 1.5, Date(timeIntervalSince1970: 0), Data([1]), URL(string: "a:b")!]
  for x in xs { let o = ob21(x); print(o is NSNumber, o is NSString, o is NSArray, o is NSDictionary, o as? Int as Any, o as? String as Any, o as? [Int] as Any, o as? [String: Int] as Any, o as? Bool as Any, o as? Double as Any, o as? Date == x as? Date) }
  let n: NSString = "abc"; print(n as String, (n as Any) as? String ?? "-", "x" as NSString, (["a": 1] as NSDictionary) as? [String: Int] as Any, NSNumber(value: 3) as? Int as Any, NSNumber(value: 3.5) as? Int as Any)
  let e: Error = NSError(domain: "d", code: 4); print((e as NSError).code, e is NSError, (e as? CocoaError) == nil); let o: NSObject = O21(); print((o as? O21)!.a, Mirror(reflecting: o).children.map { $0.label! })
}
