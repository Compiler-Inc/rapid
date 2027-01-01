import CoreImage
import CoreImage.CIFilterBuiltins

func useFilter() {
    let filter = CIFilter.copyMachineTransition()
    filter.width = 3
    say("\(filter.width)")
}
