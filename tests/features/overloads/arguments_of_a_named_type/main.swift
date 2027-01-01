print(another(.success(1), Box()), own(.failure(.small), Box()), any(.success(3), Box()), separator: "\n")
print(pairs(Derived()))
print(try await resume(.success(4)))
do { print(try await resume(.failure(.small))) } catch { print("error", error) }
