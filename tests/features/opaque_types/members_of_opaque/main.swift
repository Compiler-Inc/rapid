let made = two(4)
print(made.make(), type(of: made), one("x").make())
for item in Source(value: 3).changed({ "\($0)!" }) { print(item) }
print(Array(Source(value: "a").changed { $0 + "b" }), Source(value: 2.5).twice()!.count)
for item in Source(value: "b").twice()! { print(item) }
for line in uses() { print(line) }
