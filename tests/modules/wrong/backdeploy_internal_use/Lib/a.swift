func inner() {}
@available(macOS 12, *) @backDeployed(before: macOS 27.0) public func f() { inner() }
