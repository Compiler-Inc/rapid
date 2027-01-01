func plusOne(_ a: Int32) -> Int32 { a + 1 }
typealias Step = @convention(c) (Int32) -> Int32

let named: Step = plusOne
let pair: (name: String, run: Step) = ("pair", plusOne)

struct Row { let name: String; let run: Step }

func rows() -> [Row] { [Row(name: "one", run: plusOne), Row(name: "ten", run: { $0 * 10 })] }

func calls() -> String {
    var list: [Step] = [plusOne, { $0 - 1 }]
    list.append(named)
    let maybe: Step? = plusOne
    let all = rows().map { "\($0.name) \($0.run(4))" } + list.map { "\($0(20))" }
    return all.joined(separator: ", ") + " \(pair.name) \(pair.run(1)) \(maybe!(6))"
}
