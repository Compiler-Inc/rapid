struct TupleBox { let pair: (Int, Int); init(_ pair: (Int, Int)) { self.pair = pair } }
func badTuple(_ pair: borrowing (Int, Int)) -> TupleBox { TupleBox(pair) }
