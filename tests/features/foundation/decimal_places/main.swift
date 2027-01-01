import Foundation

let basket = Basket()
basket.add(.once(Decimal(string: "9.99")!))
basket.add(.monthly(Decimal(string: "1.05")!, months: 12))
basket.add(.free)
print(basket.total, basket.charges.count, basket.total < Basket.limit)

var offer = Offer(price: 20, intro: nil, name: "year")
print(offer.intro == nil, cheaper(offer.price, 7))
offer.intro = Decimal(string: "-0.5")
offer.price.negate()
print(offer.price, offer.intro!, offer.name)

let (amount, count) = both(offer.price, 3)
print(amount, count, each(amount) { $0 / 2 })
print(first([Decimal(1), Decimal(2)])!, first([Decimal]()) == nil)
let any: Any = offer.price
print((any as? Decimal) == offer.price)
print(MemoryLayout<Decimal>.size, MemoryLayout<Decimal?>.size, MemoryLayout<Offer>.size, MemoryLayout<Charge>.size)
