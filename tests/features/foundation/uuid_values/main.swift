import Foundation

let text = "e621e1f8-c36c-495a-93fc-0c247a3e6e5f"
var index = DeviceIndex()
if let lamp = Device(idText: text, slot: -3, name: "lamp"), let fan = Device(idText: text.uppercased(), slot: 90, name: "fan") {
    print(lamp.shortID, lamp.firstAndLastByte, lamp.id == fan.id, lamp == fan)
    print(index.insert(lamp)?.name ?? "new", index.insert(fan)?.name ?? "new", index.count)
    print(index.find(lamp.id)?.name ?? "missing", index.find(patternID(1)) == nil)
}
print(patternID(250).uuidString)
if let other = Device(idText: patternID(16).uuidString, slot: 5, name: "door") {
    _ = index.insert(other)
}
print(index.ids(), index.count)
print(Device(idText: "not-an-id", slot: 0, name: "") == nil)
