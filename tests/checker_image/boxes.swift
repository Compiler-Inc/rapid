struct P { var f = 2.5; var a = [2.5]; func g() -> Double { 2 } }
func made() -> P? { nil }
class Animal {}
class Cat: Animal {}
class Dog: Animal {}
let d: Double? = nil, one = 1
let cat: Cat? = nil, dog = Dog()
let chain: Any = made()?.f ?? 1
let plain: Any = d ?? 1
let called: Any = made()?.g() ?? 1
let element: Any = made()?.a[0] ?? 1
let equal: any Equatable = made()?.f ?? 1
let maybe: Any? = made()?.f ?? 1
let sum: Any = made()?.f ?? 1 + 1
let plainSum: Any = d ?? 1 + 2
let whole: Any = d ?? one
let chainWhole: Any = made()?.f ?? one
let alone = made()?.f ?? 1
let either = cat ?? dog
let animal: Animal = cat ?? dog
let anyAnimal: Any = cat ?? dog
