import Foundation

print(price("0.1") + price("0.2") == price("0.3"), price("oops"))
let invoice = Invoice(lines: [(3, price("19.99")), (12, price("0.335")), (-1, price("5"))], taxPercent: price("7.5"))
print(invoice.subtotal, invoice.total.text)
print(invoice.total.rounded(2).text, invoice.total.rounded(0, .up).text)
let half = Money(amount: price("2.125"), currency: "USD")
print(half.rounded(2).text, half.rounded(2, .plain).text, half.rounded(2, .down).text)
print((half + half).text, half < invoice.total, max(half, invoice.total).currency)
print(price("123456789012345678901234567890") * 2, NSDecimalNumber(decimal: half.amount).doubleValue)
print(half.amount.isSignMinus, (-half.amount).isSignMinus, half.amount.exponent)
