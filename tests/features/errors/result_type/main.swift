for key in ["width", "height", "depth", "x", ""] {
    print(show(lookup(key)))
}
if case .success(let value) = half("width") {
    print(value)
}
print(half("dy") == .failure(.tooShort(2)))
for pair in [("width", "height"), ("width", "weight"), ("w", "height")] {
    switch captured(pair.0, pair.1) {
    case .success(let value): print("area \(value)")
    case .failure(let error): print("failed \(error)")
    }
}
