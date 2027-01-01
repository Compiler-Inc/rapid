import Observation
@Observable final class Model { var n = 1; @ObservationIgnored var k = 2; func up() { outer: for _ in 0..<2 { n += 1; continue outer } } }
let m = Model(); m.up(); print(m.n)
