import SynthBase
import SynthExt

func runRecordCheck() -> (Int32, Int32) {
    var node = synth_node(value: 17, flags: 5)
    return withUnsafeMutablePointer(to: &node) { ptr in
        (synth_base_value(ptr), synth_ext_flags(ptr))
    }
}
