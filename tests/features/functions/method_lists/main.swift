Counter.list[0].1(Counter(n: 4))()
Counter.typed[0].1(Counter(n: 5))()
print(try Counter.made(Counter(n: 1))(2), try Counter.direct(Counter(n: 1))(3), Counter.own())
print(Counter.labelled.0(Counter(n: 1))(2, 3), Counter.labelled.1(Counter(n: 2))(2, 3))
Counter.computed(Counter(n: 6))()
print(try Counter.apply(Counter(n: 8)))
print(Value.all.map { $0.0 + "\($0.1(Value())())" }, Value.names())
print(Box.open(Box(item: "a")), Box<Int>.getter(Box(item: 3))())
print(Person.greet(Person(name: "Ada")), Way.all[0](.up)())
for t in Suite.allTests { print(t.0); try t.1(Suite())(); try t.1(Below())() }
for t in Suite.throwing { print(t.0); try t.1(Suite())(); try t.1(Below())() }
for t in Suite.more { print(t.0); try t.1(Suite())(); try t.1(Below())() }
Suite.found[0].1(Below())()
for t in Below.below { t.1(Below())() }
print(type(of: Counter.list), type(of: Counter.made), type(of: Value.all), type(of: Suite.found), type(of: Suite.throwing), type(of: Below.below))
print(Screen.run(), await outside())
kinds()
