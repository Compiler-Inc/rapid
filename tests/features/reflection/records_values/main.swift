// What the runtime finds in the records of existentials, functions, tuples and metatypes that other files define.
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

show("exist_shapes", valuesExistShapes(), typesExistShapes())
show("existentials", valuesExistentials(), typesExistentials())
show("function_types", valuesFunctionTypes(), typesFunctionTypes())
show("functions", valuesFunctions(), typesFunctions())
show("local_types", valuesLocalTypes(), typesLocalTypes())
show("metatypes", valuesMetatypes(), typesMetatypes())
show("opaques", valuesOpaques(), typesOpaques())
show("structural", valuesStructural(), typesStructural())
show("two_exist_comp", valuesTwoExistComp(), typesTwoExistComp())
show("two_exist_plain", valuesTwoExistPlain(), typesTwoExistPlain())
show("two_fn_async", valuesTwoFnAsync(), typesTwoFnAsync())
show("two_fn_c", valuesTwoFnC(), typesTwoFnC())
show("two_fn_names", valuesTwoFnNames(), typesTwoFnNames())
show("two_fn_typed", valuesTwoFnTyped(), typesTwoFnTyped())
show("two_functions", valuesTwoFunctions(), typesTwoFunctions())
show("two_opaque_fn", valuesTwoOpaqueFn(), typesTwoOpaqueFn())
show("two_sel_ptr", valuesTwoSelPtr(), typesTwoSelPtr())
show("two_tuple_generic", valuesTwoTupleGeneric(), typesTwoTupleGeneric())
show("unicode", valuesUnicode(), typesUnicode())
show("raw_ident", valuesRawIdent(), typesRawIdent())

