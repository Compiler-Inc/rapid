// `~Copyable` and `~Escapable` under other names, in compositions: the types, and so the symbols, are the same.
typealias NoCopy = ~Copyable
typealias NoEscape = ~Escapable
typealias Neither = NoCopy & NoEscape

func size<Value: ~Copyable & ~Escapable>(_ type: Value.Type) -> Int { MemoryLayout<Value>.size }
func one(_ type: any NoCopy.Type) -> Int { size(type) }
func same(_ type: any (NoCopy & NoCopy).Type) -> Int { size(type) }
func both(_ type: any (NoCopy & NoEscape).Type) -> Int { size(type) }
func mixed(_ type: any (NoCopy & ~Escapable).Type) -> Int { size(type) }
func nested(_ type: any (Neither & NoCopy).Type) -> Int { size(type) }
