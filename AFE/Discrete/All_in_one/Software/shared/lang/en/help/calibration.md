# Calibration database

Each board has its own calibration file, `results/calib/<serial>.json`. The calibrating functions store their results there:

- **X-2**: squelch and disconnect trip per code, the codes of the target trips
- **X-1**: the IDELAY tap of the slave sampler (TAP_S)
- **P5**: PLL VTUNE at 480 MHz
- **D5**: CDR V_A at 480 MHz
- **D9**: CDR IDELAY centre tap
- **T8**: TX amplitude per DAC code

The **Calibration** window lists the values with their source and time. **Edit** changes a value (the source becomes `operator`), **x** removes it, and the history shows every change.

**Apply calibrated defaults** writes the stored codes into the blocks (V_SQ, V_DISC, TAP_S, PLL VTUNE, CDR V_A and IDELAY). The conversions, such as the RX trip in mV, read the database directly.

See also: [Procedures](procedures), [Contents](index).
