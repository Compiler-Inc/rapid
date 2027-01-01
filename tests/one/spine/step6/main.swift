print(number(nil), number(7))
print(either(nil, nil) as Any, either(nil, 2) as Any, either(1, 2) as Any)
print(text(nil), text("some"))
print(tag(nil, Tag("b")).name, tag(Tag("a"), Tag("b")).name)
var calls = 0
print(called(5, { calls += 1; return 9 }), calls, called(nil, { calls += 1; return 9 }), calls)
