let a = Holder(both: Ticket.self)
let b = Holder(noCopy: Int.self)
let c = Holder(noEscape: String.self)
let d = Holder(name: "ok")
let m = Mirror(reflecting: a)
let childLabels = m.children.map { $0.label ?? "" }
print(a.tag(), b.tag(), c.tag(), d.tag(), MemoryLayout<Holder>.size, childLabels)
