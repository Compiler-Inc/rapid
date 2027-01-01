protocol Walker {
    var position: Int { get }
    mutating func step()
    mutating func jump(by distance: Int) -> Int
}

struct Rabbit: Walker {
    var energy: Double = 3
    var position = 10
    var trail: [Int] = []

    mutating func step() {
        trail.append(position)
        position += 4
        energy -= 0.5
    }

    mutating func jump(by distance: Int) -> Int {
        let old = position
        position += distance * 2
        return old
    }
}

final class Snail: Walker {
    var position = 100

    func step() {
        position -= 1
    }

    func jump(by distance: Int) -> Int {
        return position
    }
}
