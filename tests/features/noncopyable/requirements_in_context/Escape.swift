struct EscapeBox<U> {}
func independent<T>(_ value: EscapeBox<T>) {}
func dependent<T: ~Escapable>(_ value: EscapeBox<T>) {}
