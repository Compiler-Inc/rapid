var crate: Crate? = fill(1, locked: false)
if let current = crate { swapFirst(of: current, for: "z") }
crate?.second = nil
print("second cleared")
crate?.rest.removeLast()
print("last removed")
crate = nil
print("--")
crate = fill(22, locked: true)
print("filled")
crate = fill(3, locked: false)
print("replaced")
crate = nil
print("end")
