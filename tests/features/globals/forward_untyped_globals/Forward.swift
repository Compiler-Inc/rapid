private let _allItems = makeItems(except: [])
private let _filteredItems = makeItems(except: _excluded)
private let _baseItems = ["alpha", "beta", "gamma"]
private var _excluded = _extraExcluded + ["beta"]
private var _extraExcluded = ["gamma"]

private func makeItems(except excluded: [String]) -> [String] {
    var out: [String] = []
    for item in _baseItems {
        if !excluded.contains(item) {
            out.append(item)
        }
    }
    return out
}

func forwardSummary() -> String {
    return "\(_allItems.count) \(_filteredItems.joined(separator: ",")) \(_excluded.count)"
}
