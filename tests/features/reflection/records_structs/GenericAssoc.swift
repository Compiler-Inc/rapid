struct Al44<A: Collection> { var c: A; var i: A.Index; var e: A.Element? }
func valuesGenericAssoc() -> [Any] { [Al44(c: [1, 2], i: 0, e: 1)] }
func typesGenericAssoc() -> [Any.Type] { [Al44<[Int]>.self, Al44<String>.self, Al44<Set<Int>>.self] }
