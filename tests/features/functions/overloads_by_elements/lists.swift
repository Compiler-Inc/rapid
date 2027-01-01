import CoreGraphics

protocol Named { var name: String { get } }
struct Dog: Named { var name = "dog" }
class Base {}
final class Derived: Base {}

func maybe(_ x: [Int?]) -> String { "Int?" }
func maybe(_ x: [Any]) -> String { "Any" }
func hashed(_ x: [AnyHashable]) -> String { "AnyHashable" }
func hashed(_ x: [Any]) -> String { "Any" }
func named(_ x: [any Named]) -> String { "Named" }
func named(_ x: [Any]) -> String { "Any" }
func based(_ x: [Base]) -> String { "Base" }
func based(_ x: [AnyObject]) -> String { "AnyObject" }
func number(_ x: [Double]) -> String { "Double" }
func number(_ x: [CGFloat]) -> String { "CGFloat" }
func number(_ x: [Any]) -> String { "Any" }
func whole(_ x: [Double]) -> String { "Double" }
func whole(_ x: [Int]) -> String { "Int" }
func unique(_ x: Set<AnyHashable>) -> String { "Set AnyHashable" }
func unique(_ x: [Any]) -> String { "Any" }
func mixed(_ x: [Int?], _ y: Any) -> String { "Int? Any" }
func mixed(_ x: [Any], _ y: Int) -> String { "Any Int" }
func wrapped(_ x: [AnyHashable]?) -> String { "AnyHashable" }
func wrapped(_ x: [Any]) -> String { "Any" }
func nested(_ x: [[Int?]]) -> String { "Int?" }
func nested(_ x: [[Any]]) -> String { "Any" }
