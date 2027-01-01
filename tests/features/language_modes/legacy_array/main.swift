import Foundation

let bytes = (0..<5).map { UInt8($0 * 3) }
let all = Data(bytes: bytes)
let tail = Data(bytes: bytes[2...])
print(all.count, tail.count, all[1], tail[0])
print("green".characters.count)
