import Foundation

for m in [Model(), Deep("x"), Deep([2.5])] as [Model] { for start in [5 as NSNumber, -5 as NSNumber, 500 as NSNumber, "s" as NSString] as [AnyObject] {
  var o: AnyObject? = start; print(code { try m.validateValue(&o, forKey: "age") }, o as? Int ?? -1)
  var q: AnyObject? = start; let holder = NSMutableDictionary(); holder["m"] = m; print(code { try holder.validateValue(&q, forKeyPath: "m.age") }, q as? Int ?? -1) } }
let f: NumberFormatter = Half(); for s in ["abc", "bad"] { var o: AnyObject?; var r = NSRange(location: 0, length: 9); print(code { try f.getObjectValue(&o, for: s, range: &r) }, o as? Double ?? -1, r.length) }
let u: NSURL = Url(string: "file:///a")!; print(code { try u.setResourceValue(nil, forKey: .nameKey) }, code { try u.setResourceValue(3, forKey: .nameKey) })
try calls()
