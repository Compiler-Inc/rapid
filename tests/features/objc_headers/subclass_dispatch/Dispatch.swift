import Foundation

func showVehicle(_ v: Vehicle) -> String {
    v.summary()
}

func showCar(_ c: Car) -> String {
    "\(c.summary())|\(c.range())|\(c.badge())|\(c.horn())|\(c.inspectCode())"
}

func showCarMeta(_ t: Car.Type) -> String {
    "\(t.category())|\(t.fuel())"
}

func showInspectable(_ i: Inspectable) -> Int {
    i.inspectCode()
}

func run() {
    let v = Vehicle(name: "bike", wheels: 2)
    let c = Car(name: "sedan", wheels: 4)
    let e = ElectricCar(name: "bolt", wheels: 4)
    e.miles = 200
    print(showVehicle(v), Vehicle.category())
    print(showVehicle(c), showVehicle(e))
    print(showCar(c))
    print(showCar(e))
    print(showCarMeta(Car.self))
    print(showCarMeta(ElectricCar.self))
    print(showInspectable(c), showInspectable(e))
}
