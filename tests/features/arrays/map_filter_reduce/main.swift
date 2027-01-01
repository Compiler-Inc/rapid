let products = [
    Product(name: "pen", cents: 120, stock: 40),
    Product(name: "lamp", cents: 2450, stock: 3),
    Product(name: "paper, one thousand sheets", cents: 499, stock: 12),
    Product(name: "clip", cents: 5, stock: 0),
]
print(names(products))
print(names(available(products, under: 499)))
print(worth(products), worth([]))
print(cheapNames(products))
print(numbers(in: ["8", "x", "-15", "", "300"]))
print(letters(["ab", "", "cde"]))
print(running([5, -2, 10]))
print(check(products))
print(check([]))
