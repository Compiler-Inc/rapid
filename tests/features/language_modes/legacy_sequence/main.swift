import Foundation

let values = UInt8(2)..<UInt8(7)
let data = Data(bytes: values)
print(data.count, data[0], data[3])
let stride: Int16 = 2
print(values.index(values.startIndex, offsetBy: stride))
