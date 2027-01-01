var inventory = Inventory()
do {
    try inventory.receive("hinge", 40, price: 1.25, shelf: -3)
    try inventory.receive("door", 3, price: 80)
    try inventory.receive("hinge", 2, price: 1.5)
    try inventory.receive("paint", 0, price: 9)
} catch {
    print("receive failed: \(error)")
}
print(overview(inventory))
print(process([OrderLine(item: "hinge", quantity: 6), OrderLine(item: "door", quantity: 2)], &inventory))
print(process([OrderLine(item: "hinge", quantity: 6), OrderLine(item: "door", quantity: 2)], &inventory))
print(process([OrderLine(item: "window", quantity: 1)], &inventory))
print(process([OrderLine(item: "door", quantity: -1)], &inventory))
print(process([], &inventory))
print(overview(inventory))
print(inventory.history)
