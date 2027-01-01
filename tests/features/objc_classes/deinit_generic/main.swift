import Foundation

func box() {
    let b = Box(5) { print($0) }
    b.value += 1
}
box()

func pair() {
    let p = Pair("a", [1, 2]) { print("pair:", $0) }
    withExtendedLifetime(p) {
        p.other.append(3)
        print(p.other, p.value)
    }
}
pair()
