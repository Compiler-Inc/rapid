func show(_ plant: Plant) { print(type(of: plant), plant.height) }
for plant in [Plant(height: 0), Oak(height: 10)] {
    show(plant.cutting())
    show(plant.grown())
    show(plant.asPlant())
    show(plant.bed()[1])
    show(plant.sameKind())
}
show(Oak.planted()!)
print(Oak(seed: -1) == nil)
show(Oak(height: 1).acorn())
show(Oak(height: 1).young())
print(Moss(shade: 4).spread().shade)
