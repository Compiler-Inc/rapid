import Foundation

let tank = Tank()
let observations = watch(tank)
tank.valve.turns = 4
let other = Valve()
other.turns = 9
tank.valve = other
other.turns = 10
tank.overflow = Valve()
tank.overflow?.turns = 7
tank.overflow = nil
print(observations.count)
