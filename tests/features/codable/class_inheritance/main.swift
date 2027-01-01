let plain = Vehicle(wheels: 3, name: "trike")
let heavy = Truck(name: "hauler", load: 12.75, trailer: "flat bed")
let fleet: [Vehicle] = [plain, heavy, Truck(name: "van", load: -1.5, trailer: nil)]
for entry in fleet {
    print(try vehicleText(entry))
}
let back = try truck(from: try vehicleText(heavy))
print(back.summary(), back !== heavy)
let base = try vehicle(from: try vehicleText(heavy))
print(base.summary(), base is Truck)
