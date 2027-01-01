let list = Counted(source: List(items: [7, 8]))
list.give(to: Printer(name: "number"))
print(list.both("note", Printer(name: "alone")))
Counted(source: Counted(source: List(items: ["a"]))).give(to: Printer(name: "word"))
