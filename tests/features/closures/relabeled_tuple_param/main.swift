func reshape(_ input: [String: [Int]]?) -> [(String, Int)]? {
    return input?.map { (entry: (key: String, values: [Int])) in
        return (entry.key, entry.values.reduce(0, +))
    }
}

let out = reshape(["a": [2, 3]]) ?? []
print(out.map { "\($0.0)=\($0.1)" }.joined(separator: ","))
