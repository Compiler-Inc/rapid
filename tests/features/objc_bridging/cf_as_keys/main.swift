import CoreFoundation
import CoreGraphics

let a = "one" as CFString, b = "three" as CFString, c = CFStringCreateMutableCopy(nil, 0, a)! as CFString
print(lengths([a, b, c]).values.sorted(), distinct([a, b, c]), same(a, c), same(a, b))
print(Label(text: a, size: 1) == Label(text: c, size: 1), Set([Label(text: a, size: 1), Label(text: c, size: 1)]).count)
let shelf = Shelf(), gray = CGColorSpaceCreateDeviceGray(), rgb = CGColorSpaceCreateDeviceRGB()
shelf.store(gray, for: "g"); shelf.store(rgb, for: "r"); shelf.store(rgb, for: "g")
print(shelf.order, shelf.holds(rgb, at: "g"), shelf.holds(gray, at: "g"), shelf.holds(nil, at: "x"))
