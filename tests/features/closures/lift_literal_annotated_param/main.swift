let items: [Int?] = [1, 2, 3]
let lifted: [Int]? = items.reduce([], { (acc: [Int]?, elem: Int?) -> [Int]? in
    acc.flatMap { (vals: [Int]) -> [Int]? in
        elem.map { vals + [$0] }
    }
})
print(lifted ?? [])
