var record = Record(name: "kim")
print(fill(&record))
let height: Int = record.height
record.name = "lee"
print(height, record.name, record.size)
let proxy = Proxy(Shape(width: 2.5, sides: 4, title: "box"))
print(grow(proxy))
print(proxy.width, proxy.sides, proxy.title, proxy.writes)
