protocol Item {
    var tag: String { get }
}

struct Alpha: Item {
    var tag = "a"
}

struct Beta: Item {
    var tag = "b"
}

struct Fault: Error {
    var code = 1
}

struct Holder<T> {
    var value: T
}

enum Packet {
    case one(any Item)
}

@dynamicMemberLookup
struct DynBox {
    subscript(dynamicMember name: String) -> any Item { Alpha() }
}

struct SingleIndex {
    subscript(_ i: Int) -> any Item { Alpha() }
}

struct MultiBox {
    var p: any Item = Alpha()
    func p(_ i: Int) -> Int { i }
    func getItem() -> any Item { Alpha() }
    func sameRet(_ x: Int) -> any Item { Alpha() }
    func sameRet(_ x: String) -> any Item { Beta() }
    func diffRet(_ x: Int) -> any Item { Alpha() }
    func diffRet(_ x: String) -> Int { 1 }
    subscript(_ i: Int) -> any Item { Alpha() }
    subscript(_ s: String) -> any Item { Beta() }

    func implicitSelfChecks() -> String {
        "\(tt(getItem())),\(tt(sameRet(1))),\(tt(diffRet(1))),\(tt(p))"
    }
}

func tt<T>(_ x: T) -> String { "\(T.self)" }
func req<T: Item>(_ x: T) -> String { "\(T.self)" }
func reqOpt<T: Item>(_ x: T?) -> String { "\(T.self)" }
func opt<T>(_ x: T?) -> String { "\(T.self)" }
func io<T>(_ x: inout T) -> String { "\(T.self)" }
func pairSame<T>(_ a: T, _ b: T) -> String { _ = (a, b); return "\(T.self)" }
func boxed<T>(_ x: T) -> Holder<T> { Holder(value: x) }
func producer<T>(_ x: T, _ f: () -> T) -> String { _ = (x, f()); return "\(T.self)" }

func makeItem() -> any Item { Alpha() }
func throwsItem() throws -> any Item { Alpha() }
func optItem() -> (any Item)? { Alpha() }

func ovArity(_ x: Int) -> any Item { Alpha() }
func ovArity(_ x: Int, _ y: Int) -> Int { 1 }
func ovLabel(a: Int) -> any Item { Alpha() }
func ovLabel(b: Int) -> Int { 1 }
func ovSameRet(_ x: Int) -> any Item { Alpha() }
func ovSameRet(_ x: Double) -> any Item { Beta() }
func ovDiffRet(_ x: Int) -> any Item { Alpha() }
func ovDiffRet(_ x: String) -> Int { 1 }

infix operator +++
func +++(_ l: any Item, _ r: any Item) -> any Item { l }

func takeClosure(_ f: (any Item) -> String) -> String { f(Alpha()) }
func takeGeneric<T>(_ x: T, _ f: (T) -> String) -> String { f(x) }
func takeNoParam(_ f: () -> String) -> String { f() }
func callSeq<S: Sequence>(_ s: S, _ f: (S.Element) -> String) -> String { s.map(f)[0] }

func runOpeningCases() -> String {
    var out: [String] = []
    let x: any Item = Alpha()
    let y: any Item = Beta()
    var z: any Item = Alpha()
    let o: (any Item)? = Alpha()
    let arr: [any Item] = [Alpha(), Beta()]
    let dict: [String: any Item] = ["a": Alpha()]
    let optArr: [any Item]? = arr
    let slice: ArraySlice<any Item> = arr[...]
    let res: Result<any Item, Fault> = .success(Alpha())
    let box = MultiBox()
    let optBox: MultiBox? = box
    let single = SingleIndex()
    let dyn = DynBox()
    let pkt = Packet.one(Alpha())
    let tup: (any Item, Int) = (Alpha(), 1)
    let fnVal: () -> any Item = { Alpha() }

    // 1. Captures, pattern bindings, and closure parameters
    let capSingle = { [x] in tt(x) }()
    let capMulti = { [x] in let _ = 1; return tt(x) }()
    let capTake = takeNoParam { [x] in tt(x) }
    let capTakeMulti = takeNoParam { [x] in let _ = 1; return tt(x) }
    var ifLet = ""
    if let m = o { ifLet = tt(m) }
    var caseLet = ""
    if case let .one(m) = pkt { caseLet = tt(m) }
    var forIn = ""
    for item in arr { forIn = tt(item); break }
    var catchRes = ""
    do { throw Fault() } catch { catchRes = tt(error) }
    var catchLet = ""
    do { throw Fault() } catch let e { catchLet = tt(e) }
    func guardCheck(_ val: (any Item)?) -> String {
        guard let g = val else { return "" }
        return tt(g)
    }
    let typedCl: (any Item) -> String = { tt($0) }
    let optMap = o.map { tt($0) } ?? ""
    let optArrMap = (optArr?.map { tt($0) } ?? []).joined(separator: ",")
    let reduceRes = arr.reduce("") { $0 + tt($1) }
    let genClosed = takeGeneric(x as any Item) { tt($0) }
    let genMulti = takeGeneric(x as any Item) { a in let _ = 1; return tt(a) }
    let seqClosed = callSeq(arr) { tt($0) }
    out.append("1:\(capSingle),\(capMulti),\(capTake),\(capTakeMulti),\(ifLet),\(caseLet),\(forIn),\(catchRes),\(catchLet),\(guardCheck(o))")
    out.append("2:\(arr.map { tt($0) }[0]),\(takeClosure { tt($0) }),\(typedCl(x)),\(optMap),\(optArrMap),\(reduceRes),\(genClosed),\(genMulti),\(seqClosed)")

    // 2. Calls, overloads, implicit self, try/try!/try?, library generic members
    let cTry = (try? tt(throwsItem())) ?? ""
    let cTryBang = tt(try! throwsItem())
    let cTryOptBang = tt((try? throwsItem())!)
    out.append("3:\(tt(makeItem())),\(tt(ovArity(1))),\(tt(ovLabel(a: 1))),\(tt(ovSameRet(1))),\(tt(ovDiffRet(1))),\(tt(fnVal())),\(cTry),\(cTryBang),\(cTryOptBang),\(tt(optItem()!))")
    out.append("4:\(box.implicitSelfChecks()),\(tt(try! res.get())),\(tt(o.unsafelyUnwrapped)),\(tt(arr.first!)),\(tt(arr.last!))")

    // 3. Subscripts, members, operators, ternary, optional chain, casts
    out.append("5:\(tt(arr[0])),\(tt(dict["a"]!)),\(tt(dict["a", default: Alpha()])),\(tt(single[0])),\(tt(box[0])),\(tt(slice[0])),\(tt(tup.0)),\(tt(box.p)),\(tt(dyn.prop))")
    out.append("6:\(tt(x +++ y)),\(tt(o ?? x)),\(tt(arr.count > 0 ? x : y)),\(tt((optBox?.getItem())!)),\(tt({ x }()))")
    out.append("7:\(tt(x as any Item)),\(tt((x as any Item))),\(tt((x as Any) as! any Item)),\(tt(((x as Any) as! any Item))),\(tt(((x as Any) as? any Item)!))")

    // 4. Allowed vs forbidden opening positions
    out.append("8:\(req(x)),\(reqOpt(x)),\(io(&z)),\(opt(x)),\(opt(o)),\(pairSame(x, y)),\(type(of: boxed(x))),\(producer(x) { y })")
    return out.joined(separator: "\n")
}
