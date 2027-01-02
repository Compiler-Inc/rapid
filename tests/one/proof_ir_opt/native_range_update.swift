@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func update(_ dst: inout [Int], _ range: Range<Int>, _ values: ArraySlice<Int>) {
    dst[range] = values
}

var dst = [0, 1, 2, 3, 4, 5]
dst.reserveCapacity(32)
let room = dst.capacity
let src = [10, 11, 12, 13, 14]
update(&dst, 1..<4, src[2...])
require(dst == [0, 12, 13, 14, 4, 5])
require(dst.capacity == room)
let saved = dst
update(&dst, 0..<2, src[1...2])
require(dst == [11, 12, 13, 14, 4, 5])
require(saved == [0, 12, 13, 14, 4, 5])
update(&dst, 2..<6, dst[0..<4])
require(dst == [11, 12, 11, 12, 13, 14])
update(&dst, 0..<4, dst[1..<5])
require(dst == [12, 11, 12, 13, 13, 14])
update(&dst, 1..<5, dst[1..<5])
require(dst == [12, 11, 12, 13, 13, 14])

update(&dst, 1..<4, src[1..<1])
require(dst == [12, 13, 14])
update(&dst, 1..<1, src[0..<2])
require(dst == [12, 10, 11, 13, 14])
update(&dst, 0..<5, src[2...])
require(dst == [12, 13, 14])
update(&dst, 3..<3, src[2..<2])
require(dst == [12, 13, 14])

var shifted = src[1...]
shifted.append(15)
shifted.removeFirst()
update(&dst, dst.indices, shifted[3...])
require(dst == [13, 14, 15])
var real = [1.0, 2.0, 3.0, 4.0]
for _ in 0..<15 {
    real[1..<3] = ArraySlice(real[1..<3].map { $0 + 0.5 })
}
require(real == [1.0, 9.5, 10.5, 4.0])
