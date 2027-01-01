struct Plain { var v = 1 }
func text(_ x: String, _ y: Int?) -> Bool { x != y }
func plain(_ x: Plain, _ y: Plain?) -> Bool { x != y }
func list(_ x: Int, _ y: [Int]?) -> Bool { x != y }
