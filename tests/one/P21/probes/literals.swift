import Foundation
struct Meters: ExpressibleByIntegerLiteral { var v: Int; init(integerLiteral v: Int) { self.v = v } }
struct Name: ExpressibleByStringLiteral { var s: String; init(stringLiteral s: String) { self.s = s } }
struct Bag: ExpressibleByArrayLiteral { init(arrayLiteral e: Int...) {} }
struct Table: ExpressibleByDictionaryLiteral { init(dictionaryLiteral e: (String, Int)...) {} }
struct Empty: ExpressibleByNilLiteral { init(nilLiteral: ()) {} }
struct Flag: ExpressibleByBooleanLiteral { init(booleanLiteral b: Bool) {} }
class C {}
func make() -> C { C() }
func mayThrow() throws -> C { C() }
func l_int() -> Int { 5 }
func l_neg() -> Int8 { -128 }
func l_u64() -> UInt64 { 0xFFFF_FFFF_FFFF_FFFF }
func l_double() -> Double { 1.5 }
func l_double_int() -> Double { 3 }
func l_float() -> Float { -2.25 }
func l_bool() -> Bool { true }
func l_string() -> String { "héllo" }
func l_ascii() -> String { "abc" }
func l_char() -> Character { "é" }
func l_scalar() -> Unicode.Scalar { "a" }
func l_static() -> StaticString { "st" }
func l_cg() -> CGFloat { 2.5 }
func l_meters() -> Meters { 7 }
func l_name() -> Name { "n" }
func l_empty() -> Empty { nil }
func l_flag() -> Flag { false }
func l_nil() -> C? { nil }
func l_nil_generic<T>(_ t: T.Type) -> T? { nil }
func l_generic<T: ExpressibleByIntegerLiteral>() -> T { 4 }
func a_ints() -> [Int] { [1, 2] }
func a_empty() -> [C] { [] }
func a_objects() -> [C] { [make(), make()] }
func a_throws() throws -> [C] { [make(), try mayThrow()] }
func a_generic<T>(_ x: T) -> [T] { [x, x] }
func a_set() -> Set<Int> { [1] }
func a_bag() -> Bag { [1, 2] }
func a_dict() -> [String: Int] { ["a": 1] }
func a_dict_empty() -> [String: Int] { [:] }
func a_table() -> Table { ["a": 1] }
func a_optional() -> [Int]? { [1] }
func n_to_cg(_ d: Double) -> CGFloat { d }
func n_to_double(_ d: CGFloat) -> Double { d }
