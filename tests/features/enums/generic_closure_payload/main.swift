let a = Box<IntProducer>(.closure { 7 })
let b = Box<IntProducer>(.value(42))
let c = Box<IntProducer>(.empty)
print(describe(a), describe(b), describe(c))
