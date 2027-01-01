class K {}
func pairAny(_ f: @escaping (Any) -> Int) -> ((Int, Int)) -> Int { f }
func objects(_ f: @escaping (Any) -> Int) -> ((K, Int)) -> Int { f }
func fromAny(_ f: @escaping () -> (Int, K)) -> () -> Any { f }
func whole(_ f: @escaping ((Any, Any)) -> Int) -> ((Int, K)) -> Int { f }
func inner(_ f: @escaping (@escaping () -> (Int, Int)) -> Int) -> (@escaping () -> (Int, Int)) -> Any { f }
