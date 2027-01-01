import CoreFoundation
import CoreGraphics

let word = "one" as CFString, space = CGColorSpaceCreateDeviceRGB(), long = CFStringCreateMutableCopy(nil, 0, word)!
print(boxed([word, word]).count, types().map { "\($0)" })
print(names(word, space, long))
let p = pair(word, space)
print(type(of: p), p.b === space, p.a === word)
print(labels([space, word]), types().map(isString), strings(types()))
