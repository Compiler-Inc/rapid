struct Oak: Named {
    static var name: String { return "oak" }
}

struct Five: Rated {
    static var rate: Int { return 5 }
}

struct Seven: Rated {
    static var rate: Int { return 7 }
}

final class LongRack: Rack<Holder<Oak>, Oak, Seven> {}

func use<S: Shown>(_ type: S.Type) {
    var shown = S(number: 4)
    shown.add(2)
    print(S.about(), shown.show(3), shown.compare(Seven()), separator: "; ")
}

func rate<S: Source>(_ source: S) -> Int {
    return S.Item.rate
}

func list<L: Listed>(_ listed: L) -> String {
    return listed.lines()
}

use(Shelf<Label<Oak>, Oak, Five>.self)
print(rate(Nested<Seven, [Label<Oak>], Oak, Five>()))
print(list(Rack<Holder<Oak>, Oak, Five>(number: 10)))
print(list(LongRack(number: 20)))
let things: [Any] = [Shelf<Label<Oak>, Oak, Seven>(number: 1), Shelf<Int, Oak, Seven>(number: 1), LongRack(number: 30)]
for thing in things {
    print((thing as? any Shown)?.show(0) ?? "not shown", (thing as? any Listed)?.line(0) ?? "not listed")
}
