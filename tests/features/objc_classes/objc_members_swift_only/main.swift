import Foundation

func dump(_ c: AnyClass) -> String {
    var out: [String] = []
    for pair: (AnyClass, String) in [(c, "-"), (object_getClass(c)!, "+")] {
        let (k, s) = pair
        var n: UInt32 = 0
        if let l = class_copyMethodList(k, &n) {
            for i in 0..<Int(n) { out.append(s + NSStringFromSelector(method_getName(l[i]))) }
            free(l)
        }
    }
    return out.sorted().joined(separator: " ")
}

final class PImpl: NSObject, ObjcProto {
    func ping() -> Int { 88 }
}

struct SImpl: SwiftProto {
    func val() -> Int { 77 }
}

print("Hub:", dump(Hub.self))
print("SubHub:", dump(SubHub.self))

let h = SubHub()
var v = 10
h.swiftInout(&v)
print("objc", h.takeObjc(3, "a"), h.takeObjcEnum(.y), h.takeObjcProto(PImpl()),
      h.takeArr([1, 2]), h.takeClosure { "n\($0)" }, h.takeOptClosure(nil),
      Hub.staticShown(), Hub.classShown(), h.finalShown(), h.extShown(), h.subShown(), h.subExtShown())
print("swift", h.swiftOwnArg(Own(6)), h.swiftStructArg(St(8)), h.swiftEnumArg(.b),
      h.swiftProtoArg(SImpl()), h.swiftOptIntArg(nil), h.swiftOptIntArg(5),
      h.swiftArrStructArg([St(1), St(2)]), h.swiftArrOptIntArg([1, nil]),
      h.swiftArrOwnOptArg([Own(1)]), h.swiftDictStructArg([1: St(2)]),
      v, h.swiftVariadic(1, 2, 3), h.swiftOpaqueArg(PImpl()),
      h.swiftGeneric(99), h.swiftTupleRet().0, h.swiftTupleRet().1,
      h[3, 4], h[St(15)], h[7].n, h.nonobjcFn(),
      h.extSwiftOnly(St(5)), h.extOptInt(12), h.subSwiftOnly(Own(4)), h.subExtSwiftOnly(8))
print("throws", (try? h.throwsStr()) ?? "", (try? h.swiftThrowsInt()) ?? 0,
      (try? h.swiftThrowsBool()) ?? false, (try? h.swiftThrowsOptStr()) ?? "",
      (try? h.swiftThrowsOwn().tag) ?? 0, (try? h[throwing: 6]) ?? 0, (try? h.throwingProp) ?? 0)
