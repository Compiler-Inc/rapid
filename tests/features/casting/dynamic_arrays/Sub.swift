class C { var v = 1 }; final class D: C {}; protocol P {}; extension Int: P {}
func a(_ x: [C]) -> [D]? { x as? [D] }
func b(_ x: [Any]) -> [Int]? { x as? [Int] }
func c(_ x: [Int]) -> [Any] { x }
func d(_ x: [String: Any]) -> [String: Int]? { x as? [String: Int] }
func e(_ x: [Int]) -> [any P] { x }
func f(_ x: Set<AnyHashable>) -> Set<Int>? { x as? Set<Int> }
func g(_ x: [String: Int]) -> [AnyHashable: Any] { x }
func h(_ x: [Any]) -> [Int] { x as! [Int] }
func i(_ x: [Any]?) -> [Int]? { x as? [Int] }
func j(_ x: [[Any]]) -> [[Int]]? { x as? [[Int]] }
