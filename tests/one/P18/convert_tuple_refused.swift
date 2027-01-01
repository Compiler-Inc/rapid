func two(_ f: @escaping (Any, Any) -> Int) -> ((Int, Int), ()) -> Int { f }
func results(_ f: @escaping () -> ((Int, Int), ())) -> () -> (Any, Any) { f }
func nested(_ f: @escaping () -> ((Int, Int), Int)) -> () -> Any { f }
func labels(_ f: @escaping () -> (a: Int, b: Int)) -> () -> Any { f }
func nestedParam(_ f: @escaping (Any) -> Int) -> (((Int, Int), Int)) -> Int { f }
func deep(_ f: @escaping (() -> Any) -> Int) -> (() -> (a: Int, b: Int)) -> Int { f }
