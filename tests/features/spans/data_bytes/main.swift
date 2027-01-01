import Foundation

print(inspectBytes(Data()))
print(inspectBytes(Data([10, 20, 30])))
print(inspectBytes(Data(0..<14)))
let large = Data(0..<32)
print(String(inspectBytes(large).prefix(20)))
print(inspectBytes(large[5..<10]))
let holder = Holder(payload: Data([99, 100, 101]))
print(inspectBytes(holder.payload))
