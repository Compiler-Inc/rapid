import Foundation

let a = NSObject()
let b = NSObject()
let item = Item(host: a)
print(isDifferentHost(item, from: a), isDifferentHost(item, from: b), isDifferentHost(nil, from: a))
print(readHost(item) === a)
