import A
import Foundation

final class Mine: Open { final let own = 11 }
final class Child: Parent { final var own = "twelve" }

func read<Root, Value>(_ root: Root, _ path: KeyPath<Root, Value>) -> String { "\(root[keyPath: path])" }

func run() {
    let marks = Marks()
    let port: ReferenceWritableKeyPath<Marks, Int> = \.airport
    marks[keyPath: port] = 20
    print(read(marks, \.airport), read(marks, \.code), marks.airport)
    print(read(Open(), \.small), read(Open(), \.wide), read(Open(), \.fixed), read(Below(), \.ratio), read(Below(), \.small))
    print(read(Generic("x"), \.value), read(Generic(1), \.count), read(Generic(1), \.seen))
    print(read(Object(), \.number), read(Object(), \.name), read(Child(), \.kept), read(Child(), \.own), read(Mine(), \.own))
    var pair = Pair()
    let deep: WritableKeyPath<Pair, Int> = \.first.airport
    pair[keyPath: deep] += 1
    print(pair.first.airport, read(pair, \.second), read(Worker(), \.id), read(pair, \.first.code))
    print([marks, Marks()].map(\.airport), \Marks.airport == port, \Pair.first.airport == \Pair.first.airport)
}
