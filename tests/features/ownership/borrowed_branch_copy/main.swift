final class Resource { var count = 0 }
func update(_ value: consuming Resource) { value.count += 1 }

func transfer(_ value: borrowing Resource, when enabled: Bool) {
    if enabled {
        update(copy value)
    }
    print(value.count)
}

let resource = Resource()
transfer(resource, when: false)
transfer(resource, when: true)
