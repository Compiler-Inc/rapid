let basket = Basket(owner: "uma")
print(watchCount(basket, name: "first"))
basket.owner = "leo"
print("owner set")
basket.count = 6
basket.count = 7
print("count set")
print(watchCount(basket, name: "second"), watchText(basket))
basket.add(5, weight: 1.5)
print(basket.count, basket.weight, basket.owner)
print(watchText(basket))
basket.owner = "max"
print(watchText(basket))
