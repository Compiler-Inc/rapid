// What the runtime finds in the records of classes and actors that other files define.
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

show("actors", valuesActors(), typesActors())
show("class_exist_refs", valuesClassExistRefs(), typesClassExistRefs())
show("class_plain", valuesClassPlain(), typesClassPlain())
show("class_refs", valuesClassRefs(), typesClassRefs())
show("generic_class", valuesGenericClass(), typesGenericClass())
show("generic_super", valuesGenericSuper(), typesGenericSuper())
show("lazies", valuesLazies(), typesLazies())
show("objc_classes", valuesObjcClasses(), typesObjcClasses())
show("objc_fields", valuesObjcFields(), typesObjcFields())
show("objc_generic", valuesObjcGeneric(), typesObjcGeneric())
show("objc_values", valuesObjcValues(), typesObjcValues())
show("private_types", valuesPrivateTypes(), typesPrivateTypes())
show("resilient_class", valuesResilientClass(), typesResilientClass())
show("two_foundation_super", valuesTwoFoundationSuper(), typesTwoFoundationSuper())
show("two_generic_mixed", valuesTwoGenericMixed(), typesTwoGenericMixed())
show("two_objc_class", valuesTwoObjcClass(), typesTwoObjcClass())
show("two_objc_named", valuesTwoObjcNamed(), typesTwoObjcNamed())
show("two_observed", valuesTwoObserved(), typesTwoObserved())
show("two_private_generic", valuesTwoPrivateGeneric(), typesTwoPrivateGeneric())
show("two_resilient_class_sub", valuesTwoResilientClassSub(), typesTwoResilientClassSub())
show("wrappers", valuesWrappers(), typesWrappers())
show("customs", valuesCustoms(), typesCustoms())
show("protocol_nested", valuesProtocolNested(), typesProtocolNested())

