let b1 = try Basket<Int>(CollectionOfOne(Result<_, Error>.success(1)))
let b2: Basket<Int> = try Basket([Result<_, Error>.success(2), .success(3)])
print(Array(b1), Array(b2))

print(collectGeneric([.success(4), .failure(TopFailure(code: 1))]))
print(collectGeneric([.success(5), Result.failure(TopFailure(code: 2))]))
print(collectGeneric([Result.success(6), Result.failure(TopFailure(code: 3))]))

print(collectPair([.left(7), Pair.right(TopFailure(code: 4))]))
print(collectPair([.left(8), .right(TopFailure(code: 5))]))

print(runLocalErrorCases())
