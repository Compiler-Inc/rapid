struct Key { let text: String }
struct Val { let num: Int }

func firstExplicit(items: [String]) -> (String) -> (key: Key, value: Val)? {
    return { prefix in
        items.compactMap { (item) -> (Key, Val)? in
            let k = Key(text: prefix + item)
            let v: Val? = Val(num: item.count)
            return v.map { (k, $0) }
        }.first
    }
}

func firstInferred(items: [String]) -> (String) -> (key: Key, value: Val)? {
    return { prefix in
        items.compactMap { item in
            let k = Key(text: prefix + item)
            let v: Val? = item.isEmpty ? nil : Val(num: item.count)
            return v.map { (k, $0) }
        }.first
    }
}

if let pair = firstExplicit(items: ["hi"])("ex:") {
    print(pair.key.text, pair.value.num)
}
if let pair = firstInferred(items: ["", "ok!"])("in:") {
    print(pair.key.text, pair.value.num)
}
