# TPS651851 power control host regression

Run from the repository root:

```powershell
python test/tps_power/run_tests.py
```

Requires Python and `g++`. The runner extracts and compiles the production
`EPDiyV7EinkPower()` and `EPDiyV7EinkPowerService()` functions, using the real
`FASTEPDSTATE` definition. Generated files stay in an OS temporary directory.

The 16 scenarios cover both ED115OC1 and ED103TC2 startup ordering, VDD and
VCOM/data guards, delayed shutdown beyond the first lost PWRGOOD, restart
during shutdown, failed writes to either shutdown register, corrupt/short
readback, failed read addressing, successful retry, and the legacy panel path.

The I2C/GPIO model supplies nominal regulator status timing and treats a mock
RTOS tick as 1 ms. It does not model voltages, capacitance, rise times, VCOM
settling, or discharge slopes. Passing this test is not evidence that TC2
Ted >= 0.5 s or either panel's physical power waveform is satisfied.

Hardware validation is pending, including TC2 testing when the panel is
available. No flashing is performed by these tests.
