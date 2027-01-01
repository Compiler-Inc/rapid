protocol Shape {}
struct Disk: Shape {}

struct Sample {
    let kind: any Shape.Type
    let value: any Shape

    var name: String { String(describing: self.kind.self) }

    func check() {
        print(String(describing: kind.self) == String(describing: kind),
              String(describing: self.kind.self) == String(describing: self.kind))
        print(String(describing: value.self) == String(describing: value),
              String(describing: self.value.self) == String(describing: self.value))
    }
}

let sample = Sample(kind: Disk.self, value: Disk())
print(sample.name)
sample.check()
let type: Any.Type = Disk.self
print(String(describing: type.self) == String(describing: type))
