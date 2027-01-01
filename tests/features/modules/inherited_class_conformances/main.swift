import Values

func read<T: Tagged>(_ value: T) -> T.Payload {
    value.load()
}

print(read(Single(9)))
print(read(Batch([3, 6])))
