import UserNotifications

func isOpen(_ s: UNAuthorizationStatus) -> Bool { s == .notDetermined }
func isAllowed(_ s: UNAuthorizationStatus) -> Bool { [.authorized, .provisional].contains(s) }
struct Sound: Equatable, Hashable { var setting: UNNotificationSetting; var style: UNAlertStyle? }
func distinct(_ s: [UNAlertStyle]) -> Int { Set(s).count }
func place(_ s: UNAlertStyle, _ all: [UNAlertStyle]) -> Int? { all.firstIndex(of: s) }
