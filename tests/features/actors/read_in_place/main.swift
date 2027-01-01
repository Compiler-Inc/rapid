let one = Station(tag: "one"), standard = Station.standard()
print(one.show(), standard, one.upper, length(one))
print(await one.meets(standard), await one.visitsOfBoth(standard), await all(standard))
