class Box { var number = 4 }

func make<Root: AnyObject, Value>(_ object: Root, _ path: WritableKeyPath<Root, Value>) -> (Value) -> Void {
    { [weak object] in object?[keyPath: path] = $0 }
}

var box: Box? = Box()
weak var reference = box
let update = make(box!, \.number)
update(12)
print(box!.number)
box = nil
update(16)
print(reference == nil)
