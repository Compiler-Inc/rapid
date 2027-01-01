let readings = [
    Reading(sensor: "door", id: -12, value: 0.1, ok: true, note: nil),
    Reading(sensor: "", id: 127, value: -1500, ok: false, note: "needs to be replaced before winter"),
]
print(page(readings, .left))
print(page([readings[1]], .right))
print(arithmetic(-6, 7))
print(containers(Size(width: 30, height: 2.5)))
print("\(1.0) \(1e20) \(0.000012) \(Double.infinity) \(1.0 / 3)")
