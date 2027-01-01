let numbers = [4, 5, 6]
print(edited(numbers), numbers)
var queue = busyDay()
print(queue.items, queue.ends)
print(queue.leave("ben"), queue.leave("zoe"), queue.items.count)
while let name = queue.serve() {
    print(name, queue.ends)
}
print(queue.items.isEmpty, queue.serve() == nil)
print(trimmed([1.5, -2, 2.5, 3.5, -1, 4.5, 5.5]))
print([Int](repeating: 7, count: 3), numbers.contains(5), numbers.contains(8))
