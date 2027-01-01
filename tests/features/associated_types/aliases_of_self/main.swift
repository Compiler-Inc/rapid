print(Counter(start: 3).made())
print(Wrapped(value: "w").made(), Wrapped(value: 2.5).made())
let helper = Counter.Helper()
helper.count = 4
print(Counter(start: 1).again(MakerContext(helper: helper, maker: Counter(start: 1))))
