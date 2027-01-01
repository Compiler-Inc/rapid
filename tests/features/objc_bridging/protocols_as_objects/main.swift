import Foundation

for i in 0 ..< 3 { print(known(object(i), by: ["NSObject", "ShownInObjC"]), object(i) === object(i)) }
print(object(3) === NSObject.self, object(0) === object(1), identifiers())
let screen = Screen()
for i in 0 ..< 3 {
    let p = object(i) as! Protocol
    print(screen.conforms(to: p), NSStringFromProtocol(p).hasSuffix(["NSObject", "Named", "ShownInObjC"][i]))
}

// The objects count their references: made and given up often, they stay.
var same = 0
for _ in 0 ..< 1000 where object(0) === object(0) && object(2) !== object(1) { same += 1 }
print(same, identifiers())
print((told("asked") as AnyObject) === object(0))
