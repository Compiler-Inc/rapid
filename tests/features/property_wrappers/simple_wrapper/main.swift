var shelf = Shelf(open: true, price: 2.5)
print(describe(shelf))
shelf.count = 12
shelf.count += 5
print(describe(shelf))
let before = shelf
shelf.remove(20)
print(describe(shelf))
shelf.count = -3
print(describe(shelf))
print(describe(before))
