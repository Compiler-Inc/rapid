func requireOptional(_ f: (inout ((Int) -> Int)?) -> Void) {}
func requireValue(_ f: (inout (Int) -> Int) -> Void) {}

func invalid(_ changeValue: (inout (Int) -> Int) -> Void,
             _ changeOptional: (inout ((Int) -> Int)?) -> Void) {
    requireOptional(changeValue)
    requireValue(changeOptional)
}
