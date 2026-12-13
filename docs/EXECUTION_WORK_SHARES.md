# Execution work in path reports

CPU shares use `native_cycles + interpreted_cycles`, also printed as
`counted_cycles`. These are accumulated guest execution cycles, including
native folded waits. They are not host CPU cost or executed-instruction shares.
The older `cycles` field remains the machine's guest-clock position: loading a
snapshot can rewind it while accumulated execution work keeps growing.

`native_percent` and `interpreted_percent` use six decimal places and are zero
for empty samples. Picture counts use completed frames; audio synthesis counts
use emitted mono samples. These different units never share a denominator.
