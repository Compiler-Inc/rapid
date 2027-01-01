class Parent { let value = 6 }
final class Child: Parent {}
var current: Child! = Child()
let parent = current as Parent
print(parent.value)
