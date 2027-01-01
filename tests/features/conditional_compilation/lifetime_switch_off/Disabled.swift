#if hasFeature(Lifetimes) || $Lifetimes || hasFeature(UnlistedSwitch) || $UnlistedSwitch
@_lifetime(borrow missing) func selected() -> Int { 0 }
#else
func selected() -> Int { 3 }
#endif
