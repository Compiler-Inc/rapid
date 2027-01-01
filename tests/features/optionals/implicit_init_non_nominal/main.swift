struct TaskList {
    var operation: ((Int, Int) -> Int)?
    static func add(_ x: Int, to y: Int) -> Int { x + y }
}
var list = TaskList()
list.operation = .init(TaskList.add(_:to:))
print(list.operation!(2, 5))
let pair: (Int, Int)? = .init((3, 8))
print(pair!.1)
