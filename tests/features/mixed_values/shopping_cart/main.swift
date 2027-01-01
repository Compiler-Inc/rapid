var cart = Cart()
print(cart.total.cents, cart.items.isEmpty)
cart.add("tea", cents: 450)
cart.add("bread", cents: 325, count: 2, note: "sliced")
let early = cart
cart.add("tea", cents: 1, count: 3, note: "green")
cart.add("bread", cents: 1)
for line in lines(cart) {
    print(line)
}
print(lines(early))
print(cart.subtotal.cents, early.subtotal.cents)
cart.discount = .percent(15)
print(cart.total.cents)
cart.discount = .fixed(Price(cents: 500), minimum: Price(cents: 2000))
print(cart.total.cents)
var other = early
other.discount = cart.discount
print(other.total.cents, early.total.cents)
