print(all().map(label))
print(all().map { $0 is any Sized }, all().map { $0 is any Drawn })
print(label(Early()), label(Later()), label(Basic()), label(Around()), label(Pair(first: "a")), label(Leaf()))
