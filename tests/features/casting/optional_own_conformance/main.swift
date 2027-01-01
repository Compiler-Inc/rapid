print(marked(nil), marked(.some(nil)), marked(5))
print(shown(nil), shown(Card()), hidden(nil), hidden(Plain()))
print(generic(Int?.none), generic(6), generic(Plain()))
print(force(nil), force(Card(n: 8)))
