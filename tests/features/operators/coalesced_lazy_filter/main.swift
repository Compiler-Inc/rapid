struct Sample {
    var data: [Int]
    var doubled: LazyMapCollection<[Int], Int> { data.lazy.map { $0 * 2 } }
}

func select(_ sample: Sample?) -> [Int] {
    let values = sample?.doubled.filter({ $0 > 2 }) ?? []
    return values
}

func fallback(_ sample: Sample?) -> [Int] {
    let values = sample?.doubled.filter({ $0 > 4 }) ?? [4]
    return values
}

let sample = Sample(data: [1, 2, 3])
print(select(sample), select(nil))
print(fallback(sample), fallback(nil))
