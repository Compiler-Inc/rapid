import SwiftUI

@MainActor
func run() {
    print(type(of: Bars(editing: true).body))
    print(type(of: Bars(editing: false).body) == type(of: Bars(editing: true).body))
    print(type(of: Three().body))
}

MainActor.assumeIsolated { run() }
