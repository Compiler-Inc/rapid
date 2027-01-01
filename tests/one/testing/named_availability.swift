// Build with main.swift and these two flags. One test runs and the other is skipped.
// -enable-experimental-feature 'AvailabilityMacro=Milestone 1.0:macOS 11.0, iOS 14.0'
// -enable-experimental-feature 'AvailabilityMacro=Milestone 2.0:macOS 99.0, iOS 99.0'
import Testing

@available(Milestone 1.0, *)
@Test func currentMilestone() {
    #expect(2 + 3 == 5)
}

@Test
@available(Milestone 2.0, *)
func laterMilestone() {
    Issue.record("The future milestone should be skipped")
}
