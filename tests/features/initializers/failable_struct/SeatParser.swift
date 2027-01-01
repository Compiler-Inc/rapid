func label(for code: String, price: Double) -> String {
    guard let seat = Seat(code: code, price: price) else {
        return "bad seat \(code)"
    }
    return "\(seat.row)/\(seat.number)/\(seat.price)"
}

func validPercentages(_ numbers: [Int]) -> [Int] {
    var result: [Int] = []
    for number in numbers {
        if let percentage = Percentage(number) {
            result.append(percentage.value)
        }
    }
    return result
}
