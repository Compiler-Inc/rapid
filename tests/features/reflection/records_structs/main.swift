// What the runtime finds in the records of structs that other files define.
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

show("c_fields", valuesCFields(), typesCFields())
show("generic_assoc", valuesGenericAssoc(), typesGenericAssoc())
show("generic_ext_req", valuesGenericExtReq(), typesGenericExtReq())
show("generic_many", valuesGenericMany(), typesGenericMany())
show("generic_nested", valuesGenericNested(), typesGenericNested())
show("generic_objc_req", valuesGenericObjcReq(), typesGenericObjcReq())
show("generic_req", valuesGenericReq(), typesGenericReq())
show("generic_self_ref", valuesGenericSelfRef(), typesGenericSelfRef())
show("generic_struct", valuesGenericStruct(), typesGenericStruct())
show("generic_weak", valuesGenericWeak(), typesGenericWeak())
show("large", valuesLarge(), typesLarge())
show("pack_struct", valuesPackStruct(), typesPackStruct())
show("resilient_struct", valuesResilientStruct(), typesResilientStruct())
show("struct_empty", valuesStructEmpty(), typesStructEmpty())
show("struct_nested", valuesStructNested(), typesStructNested())
show("struct_plain", valuesStructPlain(), typesStructPlain())
show("struct_refs", valuesStructRefs(), typesStructRefs())
show("two_cycle", valuesTwoCycle(), typesTwoCycle())
show("two_cycle_struct", valuesTwoCycleStruct(), typesTwoCycleStruct())
show("two_derived", valuesTwoDerived(), typesTwoDerived())
show("two_generic_let", valuesTwoGenericLet(), typesTwoGenericLet())
show("two_int128", valuesTwoInt128(), typesTwoInt128())
show("two_lazy_struct", valuesTwoLazyStruct(), typesTwoLazyStruct())
show("two_simd", valuesTwoSimd(), typesTwoSimd())
show("value_struct", valuesValueStruct(), typesValueStruct())
show("ncopy_deinit", valuesNcopyDeinit(), typesNcopyDeinit())
show("ncopy_generic", valuesNcopyGeneric(), typesNcopyGeneric())
show("ncopy_struct", valuesNcopyStruct(), typesNcopyStruct())
show("two_ncopy_plain", valuesTwoNcopyPlain(), typesTwoNcopyPlain())

