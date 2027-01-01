func toT23<T>(_ x: Int?) -> T? { x as? T }
func must23<T>(_ x: Int?) -> T { x as! T }
func inn23<T>(_ x: Int?, _: T.Type) -> Bool { x is T }
func deep23<T>(_ x: Int??) -> T? { x as? T }
func toAny23(_ x: Int?) -> Any? { x as Any? }
func runCastsOptionalGeneric() {
  let a: Int?? = toT23(nil); print(a as Any); let b: Int? = toT23(nil); print(b as Any); let c: Any? = toT23(nil); print(c as Any)
  let d: Int? = must23(nil); print(d as Any); let e: Any = must23(nil); print(e)
  print(inn23(nil, Int?.self), inn23(nil, Int.self), inn23(nil, Any.self), inn23(1, Int?.self), inn23(nil, String?.self))
  let g: Int?? = deep23(.some(nil)); print(g as Any); let h: Int??? = deep23(.some(nil)); print(h as Any); print(toAny23(nil) as Any)
}
