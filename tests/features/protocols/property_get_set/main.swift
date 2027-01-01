var knob: any Adjustable = Dial(label: "volume", level: 14)
var warm: any Adjustable = Heater(watts: 750, room: "hall")
print(status(of: knob))
print(status(of: warm))
let before = knob
raise(&knob, by: 5)
raise(&warm, by: -9)
print(status(of: knob))
print(status(of: warm))
print(status(of: before))
for control in reset([knob, warm, before], to: 30) {
    print(status(of: control))
}
var plain = Heater(watts: 120.5, room: "attic")
plain.level = 4
print(plain.watts, plain.level, plain.label)
