import Foundation

func show(_ title: String, _ paths: [AnyKeyPath]) {
    print(title, paths.map { $0._kvcKeyPathString ?? "-" }.joined(separator: " "))
}

show("plain", plainNames())
show("optional", optionalNames())
show("without", withoutNames())
show("inherited", inheritedNames())
show("library", libraryNames())
show("generic", genericNames(Van.self))

let vehicles = [3, 9, 6].map { radius in
    let vehicle = Vehicle()
    vehicle.wheel.radius = radius
    return vehicle
}
for vehicle in sorted(vehicles) {
    print((vehicle as! Vehicle).wheel.radius)
}
for path in plainNames().prefix(3) {
    print(vehicles[1].value(forKeyPath: path._kvcKeyPathString!) as? NSObject == vehicles[1].wheel)
}
