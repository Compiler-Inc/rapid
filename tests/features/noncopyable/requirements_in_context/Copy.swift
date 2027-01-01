struct CopyBox<T> {}
func regular<T>(_ value: CopyBox<T>) {}
func single<T: ~Copyable>(_ value: CopyBox<T>) {}
