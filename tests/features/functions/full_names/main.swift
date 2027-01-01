func pair(_ f: (String, String) -> String) -> String { f("a", "b") }

func tour(_ near: String?, _ towns: Towns, _ guide: any Guide) -> String {
    let own = near.flatMap(towns.city(named:)) ?? "none"
    let any = near.flatMap(guide.city(named:)) ?? "none"
    return own + " " + any
}

print(pair(join(_:with:)), pair(join(_:before:)))
let area = scale(value:by:)
print(area(6, 7), [1, 2, 3].map(twice(of:)))
let twins: (String) -> [String] = twice(of:)
print(twins("t"))
print([1, 2].map(Point.init(both:)), Point(both: 3).all([1, 2]))
let make = Point.init(x:y:), move = Point.moved(by:), add = Point.sum(_:plus:)
print(add(make(1, 2), move(make(3, 4))(10)))
print(tour("Rome", Towns(prefix: "T-"), Ports(prefix: "P-")), tour(nil, Ports(prefix: "x"), Ports(prefix: "y")))
let ports: Towns = Ports(prefix: "P-")
print(["", "Oslo"].map(ports.city(named:)), ports.city(code:long:)("AB", true) as Any)
do {
    print(try [4, 8].map(half(of:)))
    print(try [4, 7].map(half(of:)))
} catch let odd as Odd {
    print("odd", odd.value)
}
func wide() {
    let extra = 5
    func plus(more n: Int) -> Int { n + extra }
    print([1, 2].map(plus(more:)), (plus(more:))(1))
}
wide()
print([1, 2].map(Shape.box(side:)), Shape.line(from:to:)(1, 2))
