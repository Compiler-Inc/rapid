// Exercise the generic collection body and the bound operator on its result.
@inline(never)
func transform(_ values: ArraySlice<Int>, _ base: Int) -> Int {
    let shifted = values.map { ($0 &+ base) &* 17 }
    return shifted.reduce(3, &+)
}

enum Stop: Error { case limit }

@inline(never)
func checked(_ values: ArraySlice<Int>, _ limit: Int) -> Int {
    var visits = 0
    do {
        let mapped = try values.map { value -> Int in
            visits += 1
            if value == limit { throw Stop.limit }
            return value
        }
        return mapped.reduce(0, &+)
    } catch {
        return -visits
    }
}

let data = Array(0..<40)
for start in 0...data.count {
    let suffix = data[start...]
    let sum = (start + 39) * (40 - start) / 2
    precondition(transform(suffix, 3) == (sum + 3 * (40 - start)) * 17 + 3)
    precondition(checked(suffix, 100) == sum)
    precondition(checked(suffix, 30) == (start <= 30 ? start - 31 : sum))
}
