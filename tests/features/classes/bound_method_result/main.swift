let all = build(Repeated.self, [3, 5])
print(all[0].doubled, all[1].doubled)
let positive = select(Repeated.self, [-1, 6])
print(positive.count, positive[0].doubled)
let make = builder(Repeated.self)
print(make(7).doubled)

let source = Source()
let add = source.read().adding
print(add(2).doubled, add(7).doubled, source.reads)
