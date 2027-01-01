class Base {}
final class Child: Base {}
struct Ref<T: AnyObject> { let value: T }

func deliver<T: AnyObject>(_ value: T, _ body: (Ref<T>) -> Int) -> Int {
    body(Ref(value: value))
}

func receive(_ box: Ref<Base>) -> Int { 8 }
let child = Child()
print(deliver(child, receive))
