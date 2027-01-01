class Parent { var value = 0 }
class A: Parent {}
class B: Parent {}
func update(_ input: Parent) { input.value += 1 }
class Container {
    var a: A!
    let b = B()
    func fill() {
        a = A()
        [a, b].forEach { update($0) }
        print(a.value, b.value)
    }
}
Container().fill()
