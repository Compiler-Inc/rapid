import Dispatch

func later(_ action: @escaping @MainActor () -> Void) {
    DispatchQueue.main.async(execute: action)
}

let value: Int = await withCheckedContinuation { result in
    later {
        MainActor.preconditionIsolated()
        result.resume(returning: 4)
    }
}
print(value)
