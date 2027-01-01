protocol Marker {
    func tag() -> String
}

struct First: Marker {
    func tag() -> String { "first" }
}

struct Second: Marker {
    func tag() -> String { "second" }
}

func identity<T>(_ value: T) -> T { value }
func isPresent<T>(_ value: T?) -> Int { value == nil ? 0 : 1 }
func countList(_ items: [any Marker]) -> Int { items.count }
func countMap(_ map: [String: any Marker]) -> Int { map.count }

extension Marker {
    func checkContainers(_ other: any Marker) -> String {
        let emptyList: [any Marker] = []
        let emptyMap: [String: any Marker] = [:]
        let mixedList: [any Marker] = [self, other]
        let inferredList = [self, other]
        let reversedList = [other, self]
        let soloSelf = [self]
        let soloOther = [other]
        let mixedMap: [String: any Marker] = ["a": self, "b": other]
        let inferredMap = ["a": self, "b": other]
        let idList = identity([self, other])
        let idMap = identity(["a": self, "b": other])
        let directArr = countList([self, other])
        let directMap = countMap(["a": self, "b": other])
        let mapped = [self, other].map { $0 }
        let mappedNamed = [self, other].map { item in item }
        let mappedTyped = [self, other].map { (item: any Marker) -> any Marker in item }
        let compacted = [self, other].compactMap { $0 }
        let optMapped: [(any Marker)?] = [self, other].map { Optional($0) }
        let optSomeMapped: [(any Marker)?] = [self, other].map { Optional.some($0) }
        let a = "\(emptyList.count),\(emptyMap.count),\(mixedList.count),\(inferredList.count),\(reversedList.count)"
        let b = "\(soloSelf.count),\(soloOther.count),\(mixedMap.count),\(inferredMap.count),\(idList.count),\(idMap.count)"
        let c = "\(directArr),\(directMap),\(mapped.count),\(mappedNamed.count),\(mappedTyped.count),\(compacted.count)"
        let d = "\(optMapped.count),\(optSomeMapped.count)"
        return "\(a),\(b),\(c),\(d)"
    }

    func checkOptionalsAndTernaries(_ other: any Marker, flag: Bool) -> String {
        let optOther: (any Marker)? = other
        let optSelf: (any Marker)? = self
        let optNil: (any Marker)? = nil
        let wrapped = Optional(other)
        let wrappedSelf: (any Marker)? = Optional(self)
        let ternary = flag ? self : other
        let ternaryOpt = flag ? other : nil
        let ternarySelfOpt: (any Marker)? = flag ? self : nil
        let eqOther = other == nil ? 0 : 1
        let neqOther = other != nil ? 1 : 0
        let nilEqOther = nil == other ? 0 : 1
        let eqOptOther = optOther == nil ? 0 : 1
        let eqOptSelf = optSelf == nil ? 0 : 1
        let eqOptNil = optNil == nil ? 1 : 0
        let eqWrapped = wrapped == nil ? 0 : 1
        let eqWrappedSelf = wrappedSelf == nil ? 0 : 1
        let present = isPresent(other)
        let p1 = "\(eqOther),\(neqOther),\(nilEqOther),\(eqOptOther),\(eqOptSelf),\(eqOptNil)"
        let p2 = "\(eqWrapped),\(eqWrappedSelf),\(present),\(ternaryOpt == nil ? 0 : 1),\(ternarySelfOpt == nil ? 0 : 1)"
        return "\(ternary.tag()):\(p1),\(p2)"
    }

    func checkHelpers(_ other: any Marker) -> String {
        let asArr: [Marker] = [self, other]
        let asMap: [String: Marker] = ["k": self, "v": other]
        let nested: [[any Marker]] = [[self, other]]
        var growing: [Marker] = []
        growing.append(self)
        growing.append(other)
        let withNil = [other, nil]
        return "\(asArr.count),\(asMap.count),\(nested.count),\(growing.count),\(withNil.count)"
    }
}
