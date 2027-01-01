struct Seat: Equatable { let row: Int }
struct Label { let text: String }
class Animal { let legs: Int; init(_ legs: Int) { self.legs = legs } }
final class Bird: Animal { init() { super.init(2) } }

final class Desk {
    var held: (seat: Seat?, note: String?)?
    var pair: (Seat?, Int) = (nil, 0)
    func put(_ seat: Seat, _ label: Label?) {
        held = (seat, label?.text)
        pair = (seat, 3)
    }
}
