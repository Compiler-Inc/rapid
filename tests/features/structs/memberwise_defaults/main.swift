var first = Account(id: 7)
first.deposit(2.5)
first.deposit(4)
let copy = first
first.owner = "ada"
print(summary(of: first))
print(summary(of: copy))
print(first.log)
print(widened(Limits(), by: 3).span, Limits(high: 4).span)
