func anything(_ s: Seat) -> (a: Seat?, b: Any) { (s, 5) }

func raised(_ b: Bird) -> (Animal, count: Int?) { (b, 1) }

func nested(_ s: Seat) -> (Int, (Seat?, Any)) { (1, (s, "in")) }

func called(_ take: ((Seat?, Animal?)) -> Int) -> Int { take((Seat(row: 6), Bird())) }
