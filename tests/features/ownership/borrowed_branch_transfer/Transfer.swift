final class Resource {}

func release(_ value: consuming Resource) {}

func transfer(_ value: borrowing Resource, when enabled: Bool) {
    if enabled {
        release(value)
    }
}
