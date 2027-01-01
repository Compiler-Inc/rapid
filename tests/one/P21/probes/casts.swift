import Foundation
protocol P { func p() -> Int; static func make() -> Self }
protocol Q {}
protocol K: AnyObject { func k() }
class C: K, Q { func k() {} ; required init() {} }
class D: C {}
struct S: P, Q { var c: C; func p() -> Int { 1 }; static func make() -> S { S(c: C()) } }
struct T3 { var i: Int }
enum E { case a; case b(C); case c(Int, C); indirect case d(E); case f(x: Any) }
enum G<X> { case none; case one(X) }
enum Err: Error { case bad }
func e_any(_ s: S) -> Any { s }
func e_any_int(_ s: Int) -> Any { s }
func e_p(_ s: S) -> any P { s }
func e_pq(_ s: S) -> any P & Q { s }
func e_k(_ c: C) -> any K { c }
func e_anyobject(_ c: C) -> AnyObject { c }
func e_generic<T: P>(_ t: T) -> any P { t }
func e_error() -> any Error { Err.bad }
func e_func(_ f: @escaping (Int) -> Int) -> Any { f }
func e_meta() -> Any { S.self }
func e_tuple(_ t: (Int, C)) -> Any { t }
func e_narrow(_ s: any P & Q) -> any P { s }
func e_narrow_k(_ s: any K & Q) -> any K { s }
func e_to_any(_ s: any P) -> Any { s }
func e_err_any(_ s: any Error) -> Any { s }
func e_k_any(_ s: any K) -> Any { s }
func e_opt_any(_ s: C?) -> Any { s as Any }
func e_hash(_ i: Int) -> AnyHashable { i }
func m_erase() -> any P.Type { S.self }
func m_generic<T: P>(_ t: T.Type) -> any P.Type { t }
func m_up(_ d: D.Type) -> C.Type { d }
func m_exist(_ t: any (P & Q).Type) -> any P.Type { t }
func m_obj(_ d: D.Type) -> AnyObject { d }
func o_call(_ s: any P) -> Int { s.p() }
func o_call_k(_ s: any K) { s.k() }
func o_err(_ s: any Error) -> String { s.localizedDescription }
func o_meta(_ t: any P.Type) -> any P { t.make() }
func gen<T: P>(_ t: T) -> Int { t.p() }
func o_implicit(_ s: any P) -> Int { gen(s) }
func o_mut(_ s: inout any P) -> Int { s.p() }
func t_struct(_ s: S) -> Any.Type { type(of: s) }
func t_class(_ s: C) -> C.Type { type(of: s) }
func t_generic<T>(_ s: T) -> T.Type { type(of: s) }
func t_exist(_ s: any P) -> any P.Type { type(of: s) }
func t_exist_k(_ s: any K) -> any K.Type { type(of: s) }
func t_error(_ s: any Error) -> any Error.Type { type(of: s) }
func t_any(_ s: Any) -> Any.Type { type(of: s) }
func t_meta(_ s: C.Type) -> C.Type.Type { type(of: s) }
func k_is(_ x: Any) -> Bool { x is S }
func k_is_class(_ x: C) -> Bool { x is D }
func k_opt(_ x: Any) -> S? { x as? S }
func k_opt_int(_ x: Any) -> Int? { x as? Int }
func k_opt_class(_ x: C) -> D? { x as? D }
func k_opt_generic<T>(_ x: Any) -> T? { x as? T }
func k_opt_exist(_ x: Any) -> (any P)? { x as? any P }
func k_opt_obj(_ x: AnyObject) -> C? { x as? C }
func k_opt_k(_ x: C) -> (any K & P)? { x as? any K & P }
func k_opt_err(_ x: any Error) -> Err? { x as? Err }
func k_opt_errclass(_ x: any Error) -> C? { x as? C }
func k_opt_o(_ x: C?) -> D? { x as? D }
func k_force(_ x: Any) -> S { x as! S }
func k_force_class(_ x: C) -> D { x as! D }
func k_force_generic<T>(_ x: Any) -> T { x as! T }
func k_force_int(_ x: Any) -> Int { x as! Int }
func k_array(_ x: [C]) -> [D]? { x as? [D] }
func k_array_f(_ x: [C]) -> [D] { x as! [D] }
func k_array_any(_ x: [Any]) -> [Int]? { x as? [Int] }
func k_dict(_ x: [String: Any]) -> [String: Int]? { x as? [String: Int] }
func k_meta(_ x: C.Type) -> D.Type? { x as? D.Type }
func k_anymeta(_ x: Any.Type) -> (any P.Type)? { x as? any P.Type }
func k_int_generic<T>(_ x: T) -> Bool { x is Int }
func k_ns(_ x: Any) -> NSString? { x as? NSString }
func v_up(_ d: D) -> C { d }
func v_array(_ d: [D]) -> [C] { d }
func v_array_any(_ d: [Int]) -> [Any] { d }
func v_dict(_ d: [String: D]) -> [String: C] { d }
func v_set(_ d: Set<String>) -> Set<AnyHashable> { d }
func v_tuple(_ d: (D, Int)) -> (C, Any) { d }
func u_a() -> E { .a }
func u_b(_ c: C) -> E { .b(c) }
func u_c(_ c: C) -> E { .c(1, c) }
func u_d(_ c: E) -> E { .d(c) }
func u_f(_ c: Any) -> E { .f(x: c) }
func u_g<X>(_ x: X) -> G<X> { .one(x) }
func u_gn<X>(_ x: X.Type) -> G<X> { .none }
func u_gi() -> G<Int> { .one(4) }
func p_make(_ c: C) -> (Int, C) { (1, c) }
func p_elem(_ t: (Int, C)) -> C { t.1 }
func p_elem_make() -> C { (1, C()).1 }
func p_generic<T>(_ t: T) -> (T, Int) { (t, 1) }
func some1() -> some P { S.make() }
func some2() -> Int { some1().p() }
func x_gen(_ s: any Sequence<Int>) -> Any { s.makeIterator() }
