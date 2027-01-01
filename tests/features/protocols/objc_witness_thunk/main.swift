import Foundation

let g = Greeter(count: 3)
print(callGeneric(g, "a"))
print(callExistential(g, "b"))
let t = Tag(text: "ok")
print(callLabel(t))
let o = makeDefault(NSObject.self)
print(o.isEqual(o))
