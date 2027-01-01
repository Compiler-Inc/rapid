import Foundation

let a = checkQualifiedTypeOf(NSError(domain: "test", code: 1))
let b = checkQualifiedTypeOf(BoxedErr())
print(a.0, a.1, a.2, b.0, b.1, b.2)
