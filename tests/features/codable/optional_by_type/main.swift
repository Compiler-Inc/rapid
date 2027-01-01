print(try text(Box<Int?>(value: nil, size: 1)), try text(Box<Int?>(value: 4, size: 2)))

let column = Column(["a", nil])
for cell in column.cells { print(try text(cell)) }
if let cell = read(Column<[String?]>.Cell.self, #"{"row":3}"#) { print(cell.text ?? "none", cell.row) }

print(try text(Sender<Int>.Payload(setter: "size", value: 5)))
print(try text(Sender<Int?>.Payload(setter: "size", value: nil)))
if let payload = read(Sender<Int?>.Payload.self, #"{"setter":"s","value":null}"#) { print(payload.setter, payload.value ?? -1) }
if let payload = read(Sender<Int?>.Payload.self, #"{"setter":"s"}"#) { print(payload.setter, payload.value ?? -1) }
print(try text(Sender<String>.Reply.done("x")), try text(Sender<Int>.Reply.later(first: 1, second: nil)))
if case .later(let first, let second)? = read(Sender<Int>.Reply.self, #"{"later":{"first":6}}"#) { print(first, second ?? -1) }

print(try text(Named(count: nil, text: nil, plain: 1)), try text(Named(count: 2, text: "t", plain: 3)))
if let named = read(Named.self, #"{"plain":8}"#) { print(named.count ?? -1, named.text ?? "none", named.plain) }

print(try text(Holder<Int?>(slot: nil, whole: nil, empty: nil)))
if let holder = read(Holder<Int>.self, #"{"whole":2,"empty":{"mark":9}}"#) { print(holder.slot ?? -1, holder.whole, holder.empty.mark) }
if read(Holder<Int>.self, #"{"whole":2}"#) == nil { print("empty is needed") }
