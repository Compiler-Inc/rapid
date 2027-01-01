let item = Outer.Inner(
    name: "alpha",
    tag: TopTag(code: 7),
    sib: Outer.Sibling(label: "west"),
    extra: Outer.Extra(flag: true)
)
let decoded = try roundTrip(item)
print(decoded == item, decoded.name, decoded.tag.code, decoded.sib.label, decoded.extra.flag)

let kind = Outer.Kind.text("ok")
print(try roundTrip(kind) == kind)

let entry = Box<Int>.Entry(value: 42)
print(try roundTrip(entry) == entry, entry.value)
