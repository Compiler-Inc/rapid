func choose(_ body: () async -> Int) -> Int { 2 }
func choose(_ body: () throws -> Int) -> Int { 1 }
func other(_ body: () throws -> Int) -> Int { 3 }
func other(_ body: () async -> Int) -> Int { 4 }

func ordinary() -> Int { 7 }
func throwing() throws -> Int { 8 }
func waiting() async -> Int { 9 }

print(choose { 7 }, other { 7 })
print(choose(ordinary), other(ordinary))
print(choose { () throws -> Int in 8 }, other(throwing))
print(choose(waiting), other { () async -> Int in 9 })

func pair(_ left: () throws -> Int, _ right: () throws -> Int) -> Int { 5 }
func pair(_ left: () async -> Int, _ right: () -> Int) -> Int { 6 }

print(pair(ordinary, ordinary), pair({ 1 }, { 2 }))
