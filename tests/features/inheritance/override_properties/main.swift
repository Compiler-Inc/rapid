print(Vehicle().summary, Truck().summary, Scooter().summary, separator: "\n")
let truck = Truck()
print(drive(Vehicle(), faster: 12, cargo: 9))
print(drive(truck, faster: 12, cargo: 9))
truck.load += 1
print(truck.load, truck.speed)
let scooter = Scooter()
print(drive(scooter, faster: 12, cargo: -4))
print(drive(scooter, faster: 12, cargo: -4.25))
scooter.limit = 20
scooter.speed = 21
print(scooter.speed, scooter.wheels, scooter.title)
