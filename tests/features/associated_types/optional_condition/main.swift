let none: One<Int>? = nil
let some: One<Int>? = One(item: 7)
let list: [Double]? = [1.5, 2]
print(total(none), total(some), total(list), count(list), count(Optional(some)))
print(some.top as Any, none.top as Any, some.all, One(item: "z").top!)
