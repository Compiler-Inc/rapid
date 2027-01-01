import CoreLocation
import Foundation
import LocalAuthentication

print(domains(), CLError.errorDomain == kCLErrorDomain, LAError.errorDomain == LAErrorDomain)
print(kind(CLError(.denied)))
print(kind(LAError(.userCancel)))
print(kind(LAError(.authenticationFailed)))
print(kind(NSError(domain: "mine", code: 4)))
