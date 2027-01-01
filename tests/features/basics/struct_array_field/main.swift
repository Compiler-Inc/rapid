var basket = Basket(items: [4, 9])
let before = basket
basket.add(-3)
print(basket.total, basket.items.count, before.total, before.items.count)
