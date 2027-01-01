let owner = Owner(7)
print(wrapped(Slot(owner: nil)) != nil, wrapped(Slot(owner: owner))?.owner?.number ?? 0)
print(wrapped(AnySlot(owner: nil))??.order ?? 0, wrapped(AnySlot(owner: owner))??.owner === owner)

print(lastOfOne().owner == nil)

print(describe(.taken(Slot(owner: nil))), describe(.taken(Slot(owner: owner))), describe(.free), describe(.broken), describe(nil))
print(MemoryLayout<Slot?>.size, MemoryLayout<Slot??>.size, MemoryLayout<Seat?>.size, MemoryLayout<AnySlot?>.size)
withExtendedLifetime(owner) {}
