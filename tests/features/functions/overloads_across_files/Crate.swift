final class Crate {
    let weight: Int
    init(weight: Int) { self.weight = weight }
}
func show(_ crate: Crate) -> String { return "crate \(crate.weight)" }
func showCrate() { print(show(Crate(weight: 7))) }
