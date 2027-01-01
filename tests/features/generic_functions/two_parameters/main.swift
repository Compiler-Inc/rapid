let seats = [Seat(row: 4, price: 19.5), Seat(row: -1, price: 7.25), Seat(row: 90, price: 3)]
for line in seatLines(names: ["kim", "a guest without a short name"], seats: seats) {
    print(line)
}
print(flip(seats[1], true))
let pair = swapped("left", 77)
print(pair.0, pair.1)
let small = swapped(Int8(-5), "tail")
print(small.0, small.1)
print(replaced(seats, with: "x"), replaced(["a", "b"], with: 6.5))
print(joined([1, 2, 3], [String]()).count)
