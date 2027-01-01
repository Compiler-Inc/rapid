let dry = true
print(wall(.oil), wall(.layers(2)), wall(.oil.thicker()), wall(dry ? .oil : .oil), wall(Oil()))
print(door(.oil), door(.layers(2)), door(.oil.thicker()), door(Oil()))
print(door(dry ? .oil : .layers(3)), door(dry ? .oil : nil), door(dry ? Oil() : .oil))
print(roof(.thick(2)), roof(dry ? .thick(1) : .thick(2)), roof(Oil()))
print(later { .oil }, later { .layers(4) }, later { dry ? .layers(5) : .oil }, later { return .layers(6) })
