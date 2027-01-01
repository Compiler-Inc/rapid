import SwiftUI

print(shown(EnvironmentValues()))
print(shown(changed()))
print(quiet(true), quiet(false), Transaction().isQuiet)
