let car = Car(doors: 5, engine: Engine(power: 90, fuel: "petrol"), trips: [1.5, 20.25])
let fast = tuned(car)
print(car.doors, car.engine.power, car.engine.fuel, car.trips)
print(fast.doors, fast.engine.power, fast.engine.fuel, fast.trips)
let garage = Garage(name: "north", car: fast)
raise(garage, [\.visits, \.power, \.car.engine.power])
print(garage.visits, garage.power, garage.name)
garage[keyPath: \.car.doors] = -1
print(garage.car.doors)
