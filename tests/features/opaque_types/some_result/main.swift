for row in sampler() {
    print(row)
}
print(evenTotal(10), evenNumbers(upTo: 7).count)
let pair = [stripes(width: 1), stripes(width: 2)]
print(pair.map { $0.cell(1) + $0.cell(2) })
print(paint(shifted(1, "long mark "), count: 4))
