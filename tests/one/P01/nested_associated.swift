protocol Inner { associatedtype Leaf: Equatable; var leaf: Leaf { get } }
protocol Outer { associatedtype Part: Inner; var part: Part { get } }
func same<O: Outer>(_ a: O, _ b: O) -> Bool { return a.part.leaf == b.part.leaf }
