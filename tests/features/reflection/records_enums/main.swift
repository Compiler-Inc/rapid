// What the runtime finds in the records of enums that other files define.
import Foundation

/// Addresses and the numbers of private contexts differ from run to run.
func clean(_ s: String) -> String { s.replacing(/\$[0-9a-f]{6,}/, with: "$").replacing(/0x[0-9a-f]{6,}/, with: "0x") }

func tree(_ x: Any, _ depth: Int) {
    let m = Mirror(reflecting: x), pad = String(repeating: "  ", count: depth)
    print(clean("\(pad)\(String(reflecting: m.subjectType)) style=\(m.displayStyle.map { "\($0)" } ?? "-") n=\(m.children.count)"))
    if depth < 4 { for c in m.children { print(clean("\(pad) .\(c.label ?? "-")")); tree(c.value, depth + 1) } }
    var s = m.superclassMirror
    while let u = s {
        print(clean("\(pad) super \(String(reflecting: u.subjectType)) \(u.children.map { "\($0.label ?? "-"): \(type(of: $0.value))" })"))
        s = u.superclassMirror
    }
}

func size<T>(_: T.Type) -> String {
    "\(MemoryLayout<T>.size) \(MemoryLayout<T>.stride) \(MemoryLayout<T>.alignment) \(MemoryLayout<T?>.size) \(MemoryLayout<T??>.size)"
}

func show(_ name: String, _ values: [Any], _ types: [Any.Type]) {
    print("== \(name)")
    for v in values {
        print("#", clean("\(v)"))
        var t = ""
        debugPrint(v, terminator: "", to: &t)
        print(clean(t))
        tree(v, 0)
        t = ""
        dump(v, to: &t)
        print(clean(t), terminator: "")
        print(v is AnyHashable, v is any Error, v is any CustomStringConvertible, v is any Encodable, type(of: v) is AnyClass)
    }
    for t in types {
        let n = _mangledTypeName(t)
        print(clean("\(t) | \(String(reflecting: t)) | \(n ?? "nil")"), n.flatMap { _typeByName($0) } == t)
        if let c = t as? AnyClass { print(clean(NSStringFromClass(c)), NSClassFromString(NSStringFromClass(c)) == c) }
        print(_openExistential(t, do: size))
    }
}

show("derived_kinds", valuesDerivedKinds(), typesDerivedKinds())
show("enum_indirect", valuesEnumIndirect(), typesEnumIndirect())
show("enum_multi", valuesEnumMulti(), typesEnumMulti())
show("enum_payload", valuesEnumPayload(), typesEnumPayload())
show("enum_plain", valuesEnumPlain(), typesEnumPlain())
show("enum_raw", valuesEnumRaw(), typesEnumRaw())
show("enum_single", valuesEnumSingle(), typesEnumSingle())
show("errors", valuesErrors(), typesErrors())
show("generic_enum", valuesGenericEnum(), typesGenericEnum())
show("objc_enum", valuesObjcEnum(), typesObjcEnum())
show("resilient_generic", valuesResilientGeneric(), typesResilientGeneric())
show("two_enum_big", valuesTwoEnumBig(), typesTwoEnumBig())
show("two_enum_exist", valuesTwoEnumExist(), typesTwoEnumExist())
show("two_enum_nest", valuesTwoEnumNest(), typesTwoEnumNest())
show("two_enum_refs", valuesTwoEnumRefs(), typesTwoEnumRefs())
show("two_enum_weakstruct", valuesTwoEnumWeakstruct(), typesTwoEnumWeakstruct())
show("two_resilient_enum", valuesTwoResilientEnum(), typesTwoResilientEnum())
show("ncopy_conditional", valuesNcopyConditional(), typesNcopyConditional())
show("two_marker", valuesTwoMarker(), typesTwoMarker())

