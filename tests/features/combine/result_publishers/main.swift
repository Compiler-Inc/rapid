import Combine

print(total([1, 2, 3]), total([]))
for value in [4, -1] {
    _ = failing(value).sink(receiveCompletion: { end in
        if case .failure(let error) = end { print("failed", type(of: error)) } else { print("done") }
    }, receiveValue: { print("value", $0) })
}
print(latest([1, 2]), levels([1, 1, 2.5]))
