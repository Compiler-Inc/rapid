#if canImport(DeviceCheck)
import DeviceCheck

func support() -> String {
    "present"
}
#else
func support() -> String {
    "absent"
}
#endif
