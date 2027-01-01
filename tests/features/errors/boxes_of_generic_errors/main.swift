print(name(boxed(Small(n: 4))), name(opened(Named.pair("a", 2))))
print(rethrown(Named.one), rethrown(Shared("s")))
print(name(failure(of: Holder(failure: Shared("held")))))
