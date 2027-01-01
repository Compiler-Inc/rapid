import Callbacks
print(invoke({ x, y, z in Int32(x) + Int32(y) + Int32(z * 2) }, -5))
print(applyUpdate({ value in value!.pointee += 7 }, 15))
print(applyUpdate(nil, 15))
