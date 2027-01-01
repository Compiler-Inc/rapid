var numbers = [2, 3, 4]
@MainActor func change() {
    if #available(macOS 26, *) {
        let view = numbers.span
        let first = view[0]
        var buffer = numbers.mutableSpan
        buffer[1] = first + buffer[2]
        numbers.append(7)
    } else {
        numbers[1] = numbers[0] + numbers[2]
        numbers.append(7)
    }
}
await change()
print(numbers)
