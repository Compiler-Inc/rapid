import Foundation
print(ob(1) is NSNumber, ob("s") is NSString, ob([1]) is NSArray, s("x" as NSString) as Any, s(1) as Any, n(3 as NSNumber) as Any, n(3.5 as NSNumber) as Any, ns("q") as Any, arr([1, 2] as NSArray) as Any, arr(["a"] as NSArray) as Any, dic(["a": 1] as NSDictionary) as Any, err(NSError(domain: "d", code: 4)).code, str("z"), dt(NSDate(timeIntervalSince1970: 0)) != nil, dt("a" as NSString) == nil)
enum E: Error { case a, b(Int) }; print(err(E.b(1)).domain, err(E.b(1)).code)
