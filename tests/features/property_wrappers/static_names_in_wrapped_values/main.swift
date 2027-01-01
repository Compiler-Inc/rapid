print(Implicit().sum, Implicit(plain: 1).sum)
print(Written(id: 1).sum, Written(scaled: 5).sum)
print(Shared().scaled, Shared().late)
