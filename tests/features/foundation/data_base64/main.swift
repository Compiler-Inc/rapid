import Foundation

let small = Packet(kind: 200, payload: Data("signal".utf8))
let text = armored(small)
print(hex(small.serialized()), text, checksum(small.serialized()))
print(packet(fromArmored: text) == small)
let large = Packet(kind: 7, payload: Data(repeating: 0xab, count: 700))
let back = packet(fromArmored: armored(large))
print(back?.length ?? 0, back?.payload.count ?? 0, back == large, checksum(large.payload))
print(packet(fromArmored: "AAA") == nil, packet(fromArmored: "AAAF") == nil)
var edited = small.payload
edited[1] = 0x41
edited.replaceSubrange(3..<5, with: [0x2d, 0x2d, 0x2d])
print(String(decoding: edited, as: UTF8.self), edited.count, small.payload.count, edited.firstIndex(of: 0x2d) ?? -1)
