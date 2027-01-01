class Object {}
class Value: Object {}

class Parent<T> {
  func accept(_ x: T) {}
  func make() -> T? { nil }
  func both(_ x: T, _ n: Int) {}
  func attempt(_ x: T) throws {}
  func tuple(_ x: (T, Int)) {}
}

class Child: Parent<Value> {
  override func accept(_ x: Object?) {}
  override func make() -> Value { Value() }
  override func both(_ x: Value?, _ n: Int?) {}
  override func attempt(_ x: Value?) {}
  override func tuple(_ x: (Value?, Int)) {}
}

class Bound<T: AnyObject>: Parent<T> {
  override func accept(_ x: T?) {}
}

func together<each A, each B>(_ x: repeat (each A, each B)) {}
func separate<each A, each B>(_ x: repeat each A, y: repeat each B) {}
