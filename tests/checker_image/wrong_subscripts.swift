import Foundation
struct S { subscript(i: Int) -> Int { i }; subscript(s: String) -> Int { get { 1 } } }
func a(_ s: inout S) { s[0] = 1 }
func b(_ s: inout S) { s["a"] = 1 }
func c(_ s: NSArray) { s[0] = 1 }
func d(_ s: NSDictionary) { s["a"] = 1 }
func e(_ s: NSOrderedSet) { s[0] = 1 }
func right(_ s: NSMutableArray, _ d: NSMutableDictionary, _ o: NSMutableOrderedSet) {
    s[0] = 1; d["a"] = 1; o[0] = 1; (s[0] as! NSMutableArray)[1] = 2
}
