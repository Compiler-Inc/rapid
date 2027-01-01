import Functions

func transform(_ n: Int32) -> Int32 { n + 5 }
func use(_ next: Callback?) -> Int32 { next?(8) ?? 0 }

print(use(forwardCallback(transform)))
print(use(forwardCallback(nil)))
