let home = Building(address: Building.Address(street: "Canal Lane", house: 218))
let kitchen = home.addRoom(4)
let attic = home.addRoom(31)
let inspector = Building.Inspector()
print(describe(home), inspector.brightest(in: home)?.number ?? -1)
let lamp = install("lamp", watts: 7.5, in: kitchen)
_ = install("oven", watts: 2000, in: kitchen)
_ = install("bulb", watts: 60.25, in: attic)
print(describe(home))
lamp.watts = 11
home.address.house = -3
print(describe(home))
print(inspector.brightest(in: home)?.number ?? -1, inspector.visits)
print(home.rooms[1].fixtures[0].label, home.rooms[0] === kitchen)
