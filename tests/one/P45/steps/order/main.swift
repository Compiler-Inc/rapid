nonisolated(unsafe) var made = 0
nonisolated(unsafe) var state: UInt64 = 0
func next() -> Int { made += 1; return made }
func say(_ s: String) { print(s, terminator: " ") }
func cond() -> Bool { state = state &* 6364136223846793005 &+ 1442695040888963407; return (state >> 33) % 2 == 1 }
struct Stop: Error {}
func may() throws { if cond() { throw Stop() } }
struct Solo: ~Copyable { let n: Int; init() { n = next() }; deinit { say("-\(n)") } }
final class Obj { let n: Int; init() { n = next() }; deinit { say("-\(n)") } }
struct Quad: ~Copyable { var a: Solo; var b: Solo; var c: Solo; var d: Solo }
struct Outer: ~Copyable { var q: Quad; var z: Solo }
func makeSolo() -> Solo { Solo() }
func makeObj() -> Obj { Obj() }
func makeQuad() -> Quad { Quad(a: Solo(), b: Solo(), c: Solo(), d: Solo()) }
func makeOuter() -> Outer { Outer(q: makeQuad(), z: Solo()) }
func eat(_ x: consuming Solo) { say("eat") }
func eat(_ x: consuming Obj) { say("eat") }
func eat(_ x: consuming Quad) { say("eat") }
func eat(_ x: consuming Outer) { say("eat") }
func look(_ x: borrowing Solo) { say("look") }
func look(_ x: borrowing Obj) { say("look") }
func look(_ x: borrowing Quad) { say("look") }
func look(_ x: borrowing Outer) { say("look") }
func step() { say("x") }
func end() { say("e") }
func run(_ n: Int, _ text: String, _ f: () throws -> Void) {
    for k in 0..<12 {
        made = 0; state = UInt64(n * 100 + k) &* 0x9e3779b97f4a7c15
        do { try f() } catch { say("k") }
        print("|", n, text)
    }
}
run(0, "V.cE(R|x)e", f0)
run(1, "V(.aE.cE|?)e", f1)
run(2, "V(.q.bE.zE|(R|))e", f2)
run(3, "V(.q.bE.zE|(xR|))e", f3)
run(4, "V(.q.bE.q.dE|.q.aE?)e", f4)
run(5, "VV(.q.bE.zE'.q.aE'.q.cE|)e", f5)
run(6, "V(.q.bE|?)e", f6)
run(7, "V(E|x)e", f7)
run(8, "VV(E'E|)e", f8)
run(9, "VV(E'E|x)e", f9)
run(10, "VV(E|'E)e", f10)
run(11, "V(E|xx(x|))e", f11)
run(12, "VV(E'E|)e", f12)
run(13, "V(E|x)e", f13)
for i in 0..<3 { run(i, "p0", { p0(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p1", { p1(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p2", { p2(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p3", { p3(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p4", { p4(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p5", { p5(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p8", { p8(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p9", { p9(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p10", { p10(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p12", { p12(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "p13", { p13(makeObj(), makeObj()) }) }
for i in 0..<3 { run(i, "q0", q0) }
for i in 0..<3 { run(i, "q1", q1) }
for i in 0..<3 { run(i, "q2", q2) }
for i in 0..<3 { run(i, "q3", q3) }
for i in 0..<3 { run(i, "q4", q4) }
for i in 0..<3 { run(i, "q5", q5) }
for i in 0..<3 { run(i, "q6", q6) }
